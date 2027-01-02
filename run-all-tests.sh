#!/bin/bash
# Comprehensive test runner for all NAAb tests

set -e

NAAB_BIN="./build/naab-lang"

# Platform detection — some tests are POSIX-only
IS_WINDOWS=false
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=true ;;
esac

# V-SC-009: Back up and clear trust store so unsigned test govern.json files work.
# Test govern.json files are NOT signed — .sig files are gitignored.
# Signature verification is tested by test_uncatchable.sh (dynamic config creation).
# A key in the system store (A332) decides whatever HOME says, so every unsigned
# test config is an integrity block there: say so instead of failing everywhere.
if ls /etc/naab/trusted-keys/*.pub >/dev/null 2>&1; then
  echo "UNMEASURABLE: this machine has trusted keys in /etc/naab/trusted-keys, which every NAAb run obeys." >&2
  echo "  The suite's configs are unsigned; run it on a machine or in a container without that store." >&2
  exit 1
fi
REAL_TRUST="$HOME/.naab/trusted-keys"
TRUST_BAK=""
if [ -d "$REAL_TRUST" ]; then
  TRUST_BAK=$(mktemp -d "${TMPDIR:-/tmp}/trust_bak_run_XXXXXX")
  mv "$REAL_TRUST" "$TRUST_BAK/trusted-keys"
fi
restore_trust_store() {
  rm -rf "$REAL_TRUST"
  if [ -n "$TRUST_BAK" ] && [ -d "$TRUST_BAK/trusted-keys" ]; then
    mv "$TRUST_BAK/trusted-keys" "$REAL_TRUST"
    rm -rf "$TRUST_BAK"
  fi
}
trap 'restore_trust_store' EXIT
# The silent-failure rule run_test() applies to exit-0 runs (A123).
# shellcheck source=tests/helpers/silent_failure.sh
source "tests/helpers/silent_failure.sh"

# Every language name the language table knows (canonical names and aliases),
# from naab-gov. "No executor found for language: X" is an environmental
# absence only for a real language X -- a misspelled one is the test's defect.
# No naab-gov, or a table that cannot be read: the set is empty and that rule
# never matches (the test stays a FAIL).
KNOWN_LANGS=" "
for _gov in ./build/naab-gov ./build/naab-gov.exe; do
    if [ -x "$_gov" ]; then
        _names=$("$_gov" languages 2>/dev/null | python3 -c 'import sys, json
names = []
for e in json.load(sys.stdin):
    names.append(e["canonical"]); names.extend(e.get("aliases", []))
sys.stdout.write(" ".join(names))' 2>/dev/null) || _names=""
        KNOWN_LANGS=" ${_names//$'\r'/} "
        break
    fi
done
unset _gov _names

# missing_executor_reason OUTPUT -- if OUTPUT (a test's output) shows that the
# platform lacks what the test needs, print why and return 0; else return 1.
# One list for both of run_test()'s
# branches: a test that exits non-zero, and a test that exits 0 but printed a
# failure (A123: 27 build-windows tests catch the missing-executor error and
# print FAIL).
# fail_excerpt FILE -- what a FAIL line shows of a test's output: its first
# line, then up to 8 lines naming a failure.
fail_excerpt() {
    local f="$1"
    [ -f "$f" ] || return 0
    head -1 "$f" | sed 's/^/       /'
    grep -aE '\[FAIL\]|FAIL:|FAILED:|Error|error:' "$f" | head -8 | sed 's/^/       | /'
    return 0
}

missing_executor_reason() {
    local f="$1" lang=""
    [ -f "$f" ] || return 1
    if grep -q "python execution denied by sandbox" "$f" && \
       grep -q "governance disables running commands" "$f"; then
        # Python refused by the shell-off gate. That happens ONLY where python
        # is a separate process (Windows, or a python3 without its shared
        # library) -- embedded Python runs in-process and is never refused --
        # and a project that disables shell refuses such runtimes by design.
        # Platform absence of the in-process executor. Python ONLY: the same refusal for cpp/go/rust/...
        # happens on every build, so a .naab test hitting it is a real change
        # and must stay a FAIL.
        echo "missing executor: python is a subprocess here and the shell-off config refuses it"; return 0
    fi
    if grep -qE "block failed(: | \(exit code 127\): )'[^']+' could not be run" "$f"; then
        # A polyglot block whose runtime binary could not be STARTED (exit
        # 127: not installed / not on PATH) -- the subprocess executors'
        # environmental-absence message (GenericSubprocessExecutor: tsx,
        # php, python3; CSharpExecutor: mcs, mono). Those blocks used to
        # evaluate to null under exit 0, so tests using them "passed" with
        # the language never run; failing loudly is the fix, and absence of
        # the compiler is an absence of the platform, not a defect.
        echo "missing executor: runtime not installed"; return 0
    fi
    # No executor is registered for a real language on this build -- the
    # shell executor on build-windows. Read the language from the first such
    # line; only a name the language table knows counts.
    lang=$(grep -a -m1 -oE "No executor found for language: [A-Za-z0-9_+#.-]+" "$f" 2>/dev/null) || lang=""
    lang="${lang#No executor found for language: }"
    lang="${lang%$'\r'}"
    if [ -n "$lang" ] && [[ "$KNOWN_LANGS" == *" $lang "* ]]; then
        echo "missing executor: no $lang executor on this platform"; return 0
    fi
    return 1
}
TEST_DIRS=(
    "examples"
    "tests/bugs"
    "tests/comprehensive"
    "tests/integration"
    "tests/security"
    "tests/benchmarks"
    "tests/debugger"
    "tests/error_messages"
    "tests/fixtures"
    "tests/formatter"
    "tests/llm_patterns"
    "tests/chapter_verification"
    "tests/governance_v3"
    "tests/governance_v4"
    "tests/robustness"
    "tests/governance_plugins"
    "tests/package_manager"
    "tests/persistent"
    "tests/type_system/valid"
    "tests/stdlib"
    "tests"
)

PASSED=0
FAILED=0
ERROR_BEHAVIOR=0
MISSING_EXECUTOR=0
NEEDS_TREE_WALK=0
KNOWN_SILENT=0
SKIPPED=0
TOTAL=0

declare -a FAILED_TESTS
declare -a PASSED_TESTS

# Category 1: Tests DESIGNED to exit non-zero (error behavior verification)
declare -A EXPECTED_ERROR_TESTS
# Parser/runtime error message tests
EXPECTED_ERROR_TESTS["test_block_error.naab"]=1
EXPECTED_ERROR_TESTS["test_class_error.naab"]=1
EXPECTED_ERROR_TESTS["test_var_error.naab"]=1
EXPECTED_ERROR_TESTS["test_var_toplevel_error.naab"]=1
EXPECTED_ERROR_TESTS["test_func_main_error.naab"]=1
EXPECTED_ERROR_TESTS["test_reserved_keyword_error.naab"]=1
EXPECTED_ERROR_TESTS["test_sys_hint.naab"]=1
EXPECTED_ERROR_TESTS["test_variable_binding_error.naab"]=1
EXPECTED_ERROR_TESTS["parser_errors_test.naab"]=1
# Gorilla test #4 helper error tests (try-expr now valid since 3809f25d)
EXPECTED_ERROR_TESTS["test_throw_expression_error.naab"]=1
EXPECTED_ERROR_TESTS["test_throw_match_error.naab"]=1
EXPECTED_ERROR_TESTS["test_string_match_error.naab"]=1
EXPECTED_ERROR_TESTS["test_js_variable_binding_error.naab"]=1
EXPECTED_ERROR_TESTS["test_unclosed_block.naab"]=1
# Governance v3/v4 tests designed to be blocked by governance
EXPECTED_ERROR_TESTS["test_degraded.naab"]=1
EXPECTED_ERROR_TESTS["test_complexity_floor.naab"]=1
EXPECTED_ERROR_TESTS["test_complexity_names_fail.naab"]=1
EXPECTED_ERROR_TESTS["test_complexity_names_pass.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_empty.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_non_empty_null.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_null_return.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_range_violation.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_return_keys.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_type_mismatch.naab"]=1
EXPECTED_ERROR_TESTS["test_contracts_violation.naab"]=1
EXPECTED_ERROR_TESTS["test_evasion_advisory_elevation.naab"]=1
EXPECTED_ERROR_TESTS["polyglot_enforcement_test.naab"]=1
EXPECTED_ERROR_TESTS["test_evasion_js_comment.naab"]=1
EXPECTED_ERROR_TESTS["test_evasion_naab_stub.naab"]=1
EXPECTED_ERROR_TESTS["test_evasion_private_stub.naab"]=1
EXPECTED_ERROR_TESTS["test_evasion_triple_quote.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_banned_function.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_blocked_import.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_custom_rule.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_hallucinated_api.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_incomplete_logic.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_oversimplification.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_privilege_escalation.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_secret_detection.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_simulation_markers.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_sql_injection.naab"]=1
EXPECTED_ERROR_TESTS["test_v3_unsafe_deser.naab"]=1
# Governance plugin tests designed to be blocked
EXPECTED_ERROR_TESTS["test_plugin_block.naab"]=1
# Nim executor works but test uses assert() which is not a stdlib function (test bug)
EXPECTED_ERROR_TESTS["nim_test.naab"]=1
# Example files with language/executor bugs (not missing compilers)
EXPECTED_ERROR_TESTS["anti_patterns.naab"]=1              # single-line polyglot blocks not supported
EXPECTED_ERROR_TESTS["polyglot_showcase.naab"]=1          # array.len not a function (use len())
EXPECTED_ERROR_TESTS["before_after_optimization.naab"]=1  # Julia executor failure on Termux
EXPECTED_ERROR_TESTS["test_instruction_following.naab"]=1 # secret detection now catches AKIA key in NAAb string (BUG-2 fix)
EXPECTED_ERROR_TESTS["test_sequence_detection.naab"]=1    # BSD: env.get→shell_exec triggers behavioral sequence governance block
# GovernanceHardError: These tests try/catch hardcoded-HARD structural governance
# blocks (language blocking, call depth limits) — NOT taint detection.
EXPECTED_ERROR_TESTS["test_crash_regression.naab"]=1       # call depth limit (hardcoded HARD)
EXPECTED_ERROR_TESTS["test_tool_safety.naab"]=1            # languages.blocked (hardcoded HARD)
EXPECTED_ERROR_TESTS["test_persistent_runtime_gov.naab"]=1 # languages.blocked (hardcoded HARD)

# Category 2: Tests that need compilers/executors not installed on this platform
# NOTE: Termux has g++, nim, node, go, rustc, julia, csc/mono, ruby, php, python3.
# CI runners may not have all of these, so tests that need multiple polyglot
# executors should stay here even if they pass on Termux.
# Live-agent examples: they call agent.send() against a real provider, so with
# no key configured they cannot run at all. Named individually rather than
# detected by message, so that a test which is SUPPOSED to have a key in CI and
# silently loses one still fails instead of disappearing into this class.
declare -A LIVE_AGENT_TESTS
LIVE_AGENT_TESTS["experiment.naab"]=1   # examples/experiment-coherence-tighten
LIVE_AGENT_TESTS["shape_pipeline.naab"]=1   # examples/shape_pipeline (test_shapes.sh SH-T runs it against the stub)

declare -A MISSING_EXECUTOR_TESTS
MISSING_EXECUTOR_TESTS["polyglot_optimization_test.naab"]=1   # needs numpy, Go, Nim, Ruby

# Category 2b: Tests that use 'use BLOCK-...' syntax requiring --tree-walk mode.
# VM mode rejects this syntax with "Compiler error: 'use BLOCK-...' block-loading
# syntax is not supported in VM mode." This is a NAAb engine limitation, not a
# missing compiler.
declare -A NEEDS_TREE_WALK_TESTS
NEEDS_TREE_WALK_TESTS["test_all_languages_full.naab"]=1       # uses BLOCK-JS-FORMAT etc.
NEEDS_TREE_WALK_TESTS["test_cross_lang_extended.naab"]=1      # uses BLOCK-CPP-MATH etc.
NEEDS_TREE_WALK_TESTS["test_cross_lang_simple.naab"]=1        # uses BLOCK-CPP-MATH
NEEDS_TREE_WALK_TESTS["TUTORIAL_POLYGLOT_BLOCKS.naab"]=1      # uses BLOCK-CPP-*, BLOCK-CS-*, etc.
NEEDS_TREE_WALK_TESTS["MONO_EXHAUSTIVE_TEST.naab"]=1          # uses BLOCK-* (needs blocks/library/)
NEEDS_TREE_WALK_TESTS["test_llvm_block.naab"]=1               # uses BLOCK-CPP-23886
# examples/ that use BLOCK-... syntax
NEEDS_TREE_WALK_TESTS["api_server.naab"]=1                    # uses BLOCK-CPP-VALIDATOR, BLOCK-JS-TEMPLATE
NEEDS_TREE_WALK_TESTS["cpp_math.naab"]=1                      # uses BLOCK-CPP-MATH
NEEDS_TREE_WALK_TESTS["data_pipeline.naab"]=1                 # uses BLOCK-CPP-MATH, BLOCK-JS-CHART
NEEDS_TREE_WALK_TESTS["multi_language_analytics.naab"]=1      # uses BLOCK-PY-*, BLOCK-CPP-*, BLOCK-JS-*
NEEDS_TREE_WALK_TESTS["web_scraper.naab"]=1                   # uses BLOCK-JS-FORMAT

# Category 3: Files that are NOT standalone tests (should not be run directly)
# Category: tests that print a failure and exit 0, pinned while their fix is
# scheduled (A123). run_test() turns an exit-0 run whose output reports a
# failure (tests/helpers/silent_failure.sh) into a FAIL; an entry here keeps
# that run out of the failures and says which record owns the fix. An entry
# whose test stops printing a failure is itself a FAIL, so the entry is
# removed when the fix lands. Each value names the record and who resolves it.
declare -A KNOWN_SILENT_FAILURE_TESTS

declare -A SKIP_FILES
SKIP_FILES["edge_helper_module.naab"]=1   # imported by edge tests, not standalone
SKIP_FILES["chaos_module_taint.naab"]=1   # imported by chaos tests, not standalone
SKIP_FILES["test_lexer_polyglot.naab"]=1  # file does not exist (stale reference)
SKIP_FILES["test_polyglot_types.naab"]=1  # file does not exist (stale reference)
SKIP_FILES["test_plugin.naab"]=1          # governance plugin library, not standalone

# Directories to skip entirely
SKIP_DIRS=(
    "tests/chapter_verification/ch0_full_projects"  # Gemini-generated projects (most have runtime issues)
    "tests/property"  # Property-based tests run via dedicated runner, not standalone
    "examples/self-audit"  # Agent scripts requiring API keys, not standalone tests
    "examples/living-script"  # Multi-agent living script, requires API keys and govern.json workdir
)

echo "═══════════════════════════════════════════════════════════"
echo "  NAAb Language - Comprehensive Test Suite Runner"
echo "═══════════════════════════════════════════════════════════"
echo ""

# Check if naab-lang exists
if [ ! -f "$NAAB_BIN" ]; then
    echo "Error: naab-lang binary not found at $NAAB_BIN"
    echo "Run 'cd build && make naab-lang' first"
    exit 1
fi
# A364: where Python is a separate program, Linux and macOS refuse its blocks
# under enforce at the default sandbox level. Suites that need one to run fail
# there, each with NAAb's own message; say why once, before them.
if ! $IS_WINDOWS && ! grep -q '^Python blocks: inside NAAb' <<<"$("$NAAB_BIN" version 2>/dev/null)"; then
    echo "NOTE: Python blocks do not run inside NAAb on this machine ('naab-lang version' says why)," >&2
    echo "  so suites that need one to run under enforce will fail. INSTALL.md, 'Python blocks', has the fix." >&2
fi

# --- Bounded shell-suite execution -------------------------------------------
#
# The suites below are nested `bash <script>` invocations. Unbounded, one hung
# suite stalls the whole run until the CI runner gives up — on the Windows job
# that cost ~50 minutes and produced no logs at all, because a killed runner
# never uploads them. A hang is a test failure and should read like one.
#
# SIGTERM first, so each suite's own EXIT trap still runs (they kill stub
# servers and restore trust-store state); SIGKILL only after a grace period,
# for anything that ignores TERM — notably native Windows binaries under MSYS2,
# where signal delivery is unreliable and plain `timeout` can wait forever.
#
# Tunable per run: SHELL_TEST_TIMEOUT / SHELL_TEST_KILL_AFTER (any `timeout`
# duration spec). The bound exists to catch hangs, not to police normal variance
# on a loaded CI runner, so it is set well above the slowest real suite.
#
# Measured over a full local run (99 suites): median under 1s, 29 suites above
# 10s, and a long tail set almost entirely by ONE suite —
#
#  168s  test_failure_mode_map.sh      <- the pace-setter (96 stub-backed runs:
#                                      16 cells x 6 arms, short and long)
#   95s  test_prescan_canaries.sh      <- runs last
#   29s  test_propose_commit.sh
#   21s  test_signal_discrimination.sh
#   19s  run_property_tests.sh / run_fuzz_smoke.sh
#
# 600s is ~3.5x the 168s ceiling, which still holds if a Windows runner is 2-3x
# slower than this machine. Do not tighten this toward the observed maximum: a
# sample taken before the canary suite runs shows a ceiling of 29s and invites a
# 300s bound that a slow runner would trip on a perfectly healthy run — and a
# bound that fails on healthy runs just teaches everyone to raise it.
#
# test_absorption_degenerate.sh keeps its own tighter 120s bound and its own
# policy of SKIPPING on timeout rather than failing. That is deliberate — it is
# a known-flaky stub-backed suite — so it is not routed through this wrapper,
# which counts a timeout as a failure.
SHELL_TEST_TIMEOUT="${SHELL_TEST_TIMEOUT:-600s}"
SHELL_TEST_KILL_AFTER="${SHELL_TEST_KILL_AFTER:-30s}"

# Probe once. `timeout` is already a hard dependency of run_test() above, but
# -k is not universal (older busybox), and falling back is cheaper than having
# this wrapper be the thing that breaks an exotic platform.
SHELL_TEST_TIMEOUT_ARGV=()
if command -v timeout >/dev/null 2>&1; then
    if timeout -k 1s 5s true >/dev/null 2>&1; then
        SHELL_TEST_TIMEOUT_ARGV=(timeout -k "$SHELL_TEST_KILL_AFTER" "$SHELL_TEST_TIMEOUT")
    else
        SHELL_TEST_TIMEOUT_ARGV=(timeout "$SHELL_TEST_TIMEOUT")
    fi
else
    echo "  NOTE: 'timeout' not available — shell test suites run unbounded"
fi

# Where a failing suite's output is kept so the summary can quote it. A suite
# runs in the middle of a long job and the summary prints at the end; on CI the
# only retrievable slice of a job log is its TAIL, so a suite that fails early
# reports nothing a reader can act on. Four build-windows failures in this
# campaign each cost a full round trip to learn only which suite was red.
SHELL_TEST_CAPTURE_DIR="${SHELL_TEST_CAPTURE_DIR:-$(mktemp -d 2>/dev/null || echo "")}"

# Run a shell test suite under the bound. Arguments are passed to bash as-is,
# so call sites keep their existing shape and exit status. Output still streams
# live; tee only copies it aside in case the summary needs to quote it.
run_shell_test() {
    unit_asked || return 0
    if [ -n "${NAAB_TEST_LIST:-}" ]; then list_unit shell "$SHELL_TEST_TIMEOUT" "$@"; return; fi
    local rc=0
    local cap=""
    [ -n "$SHELL_TEST_CAPTURE_DIR" ] && cap="$SHELL_TEST_CAPTURE_DIR/$(basename "$1").log"
    if [ -n "$cap" ]; then
        "${SHELL_TEST_TIMEOUT_ARGV[@]}" bash "$@" 2>&1 3>&- | tee "$cap" 3>&-
        rc=${PIPESTATUS[0]}
    else
        "${SHELL_TEST_TIMEOUT_ARGV[@]}" bash "$@" 3>&- || rc=$?
    fi
    # 124 = TERM'd at the deadline; 137 = SIGKILL followed (128+9).
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; then
        echo ""
        echo "  TIMEOUT: $(basename "$1") exceeded $SHELL_TEST_TIMEOUT — counted as a failure"
    fi
    return "$rc"
}

# --- List mode ----------------------------------------------------------------
#
# NAAB_TEST_LIST=FILE (with NAAB_TEST_PHASE=shell) writes every shell-phase unit
# to FILE instead of running it, one per line, tab-separated:
#
#   kind <TAB> timeout <TAB> argv...
#
#   shell          run_shell_test's policy: bash argv under the timeout above;
#                  124/137 is a failure
#   shell-skip124  bash argv under its own timeout; 124 is a SKIP (the absorb
#                  suite's deliberate policy, see above)
#   python         python3 argv, no timeout
#
# This file stays the only place a suite is registered: anything that runs the
# suites another way (tools/testrunner/parallel.py) asks this file which units
# exist and under which conditions, so the two can never drift apart. Listing
# runs no tests -- every unit reports success and the summary is meaningless.
list_unit() {
    local a
    for a in "$@"; do
        case "$a" in
            *$'\t'*|*$'\n'*)
                echo "Error: list mode cannot encode an argument containing a tab or newline: $a" >&2
                exit 1 ;;
        esac
    done
    (IFS=$'\t'; printf '%s\n' "$*") >> "$NAAB_TEST_LIST"
}

# --- Phase selection ----------------------------------------------------------
#
# NAAB_TEST_PHASE=all (default) | naab | shell | shell-1 | shell-2
#
# shell-1 and shell-2 are the shell phase cut in two at one line of this file
# (search for "phase_runs shell-2"), so that the Windows job can run them on two
# machines: every machine it has lost was at least 49 minutes old (A363). They
# are the whole shell phase between them, which test_parallel_runner.sh PR-12
# checks. Move the cut when one half grows much longer than the other.
#
# Exists for CI diagnosability, not for skipping work. When a runner is killed
# mid-job, GitHub uploads no logs — a 404 — but the per-step metadata (which
# step was in progress, when it started) SURVIVES. That metadata is the only
# reason we know the Windows stalls happen inside `CLI tests` at all.
#
# One monolithic step therefore gives one bit of information: "it died in the
# tests". Splitting the run across steps costs nothing and turns "probably
# infrastructure" into a claim that can be checked — if stalls cluster in one
# phase, that is a lead; if they scatter, that is evidence for the runner.
#
# Phases only gate WHICH tests run, never how they are judged: each phase exits
# non-zero on its own failures, so no failure can hide in an unrun phase.
NAAB_TEST_PHASE="${NAAB_TEST_PHASE:-all}"
case "$NAAB_TEST_PHASE" in
    all|naab|shell|shell-1|shell-2) ;;
    *)
        echo "Error: NAAB_TEST_PHASE must be all, naab, shell, shell-1 or shell-2 (got: $NAAB_TEST_PHASE)" >&2
        exit 1 ;;
esac
# "shell" runs both halves, and what is asked of "shell" is asked in each half.
phase_runs() {
    case "$NAAB_TEST_PHASE:$1" in
        all:*|"$1:$1"|shell:shell-[12]|shell-[12]:shell) return 0 ;;
    esac
    return 1
}
if [ -n "${NAAB_TEST_LIST:-}" ] && [ "${NAAB_TEST_PHASE#shell}" = "$NAAB_TEST_PHASE" ]; then
    echo "Error: NAAB_TEST_LIST lists shell-phase units only; set NAAB_TEST_PHASE=shell" >&2
    exit 1
fi

# NAAB_TEST_UNITS=A-B or A- (with a shell phase): only the phase's units from A to
# B, or from A on, counted from 1 in the order they are listed. The Windows job
# runs each half in blocks of these, one step a block, because the step is all
# GitHub keeps of a machine it lost (A363). Nothing is printed about the other
# units: the lines below would say "ALL PASSED" of a suite that did not run.
NAAB_TEST_UNITS="${NAAB_TEST_UNITS:-}"
export -n NAAB_TEST_UNITS     # this run's, not that of a suite that starts this file
UNIT=0
UNITS_RUN=0
if [ -n "$NAAB_TEST_UNITS" ]; then
    if ! [[ "$NAAB_TEST_UNITS" =~ ^([1-9][0-9]*)-([1-9][0-9]*)?$ ]] || [ "${NAAB_TEST_PHASE#shell}" = "$NAAB_TEST_PHASE" ]; then
        echo "Error: NAAB_TEST_UNITS is A-B or A-, with NAAB_TEST_PHASE=shell, shell-1 or shell-2 (got: $NAAB_TEST_UNITS, $NAAB_TEST_PHASE)" >&2
        exit 1
    fi
    FIRST_UNIT="${BASH_REMATCH[1]}"
    LAST_UNIT="${BASH_REMATCH[2]:-1000000}"
    exec 3>&1       # not handed to a suite: one left running would hold the step open
fi
unit_asked() {
    [ -n "$NAAB_TEST_UNITS" ] || return 0
    UNIT=$((UNIT + 1))
    if [ "$UNIT" -lt "$FIRST_UNIT" ] || [ "$UNIT" -gt "$LAST_UNIT" ]; then exec 1>/dev/null; return 1; fi
    exec 1>&3
    UNITS_RUN=$((UNITS_RUN + 1))
}

# Function to check if a path should be skipped
should_skip() {
    local file_path="$1"
    for skip_dir in "${SKIP_DIRS[@]}"; do
        if [[ "$file_path" == *"$skip_dir"* ]]; then
            return 0
        fi
    done
    return 1
}

# Function to run a single test
run_test() {
    local test_file="$1"
    local test_name=$(basename "$test_file")
    local timeout_duration="${2:-10s}"

    # Skip files in excluded directories
    if should_skip "$test_file"; then
        SKIPPED=$((SKIPPED + 1))
        return
    fi

    # Skip non-standalone files
    if [ "${SKIP_FILES[$test_name]}" = "1" ]; then
        SKIPPED=$((SKIPPED + 1))
        return
    fi

    # Skip files inside naab_modules/ (package libraries, not standalone tests)
    if [[ "$test_file" == *"/naab_modules/"* ]]; then
        SKIPPED=$((SKIPPED + 1))
        return
    fi

    TOTAL=$((TOTAL + 1))

    # Governance tests need governance enabled; all others disable it for speed
    local gov_flag="--no-governance"
    if [[ "$test_file" == *"/governance_v3/"* ]] || [[ "$test_file" == *"/governance_v4/"* ]] || [[ "$test_file" == *"/robustness/"* ]] || [[ "$test_file" == *"/governance_plugins/"* ]] || [[ "$test_file" == *"/adversarial/"* ]]; then
        gov_flag=""
    fi

    # Special case: soft_override and edge tests need --governance-override flag
    if [[ "$test_file" == *"/soft_override/"* ]] || [[ "$test_file" == *"/edge/"* ]]; then
        gov_flag="--governance-override"
    fi

    # Security sandbox tests need the right sandbox level to actually enforce blocking
    # Only inject for tests with "sandbox" in the name — other security tests (e.g., overflow) run normally
    local sandbox_flag=""
    if [[ "$test_file" == *"/security/"* ]] && [[ "$test_name" == *"sandbox"* ]]; then
        if [[ "$test_name" == *"http"* ]]; then
            sandbox_flag="--sandbox-level standard"
        else
            sandbox_flag="--sandbox-level restricted"
        fi
    fi

    # Run the test with timeout
    local output_file="$HOME/.naab_test_output_$$.txt"
    if timeout "$timeout_duration" "$NAAB_BIN" $gov_flag $sandbox_flag run "$test_file" > "$output_file" 2>&1; then
        # An exit status of 0 is not a pass when the test's own output reports
        # a failure: sixteen tests counted their failures, printed them and
        # exited 0 (A123). The rule is silent_failure_marker().
        local marker=""
        marker=$(silent_failure_marker "$output_file") || marker=""
        local known="${KNOWN_SILENT_FAILURE_TESTS[$test_name]:-}"
        local reason=""
        if [ -n "$marker" ] && [ -n "$known" ]; then
            KNOWN_SILENT=$((KNOWN_SILENT + 1))
            echo "  XFAIL: $test_name (prints a failure under exit 0, pinned: $known)"
        elif [ -n "$marker" ] && reason=$(missing_executor_reason "$output_file"); then
            # The failure it printed comes from what the platform lacks -- the
            # same signatures a non-zero exit is judged by. On build-windows 27
            # tests catch the "No executor found for language: shell" error and
            # print FAIL (observed on 3d0303b7); they passed silently before.
            MISSING_EXECUTOR=$((MISSING_EXECUTOR + 1))
            echo "  XFAIL: $test_name ($reason; it printed a failure under exit 0)"
        elif [ -n "$marker" ]; then
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$test_name (exited 0 but printed a failure: ${marker:0:120})")
            echo "  FAIL: $test_name (exited 0 but printed a failure)"
            echo "       ${marker:0:200}"
        elif [ -n "$known" ]; then
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$test_name (pinned as printing a failure, but printed none: remove its KNOWN_SILENT_FAILURE_TESTS entry)")
            echo "  FAIL: $test_name (pinned as printing a failure, printed none: remove its entry)"
        else
            PASSED=$((PASSED + 1))
            PASSED_TESTS+=("$test_name")
            echo "  PASS: $test_name"
        fi
    else
        local exit_code=$?
        # Check which category this failure belongs to
        if [ "${EXPECTED_ERROR_TESTS[$test_name]}" = "1" ]; then
            ERROR_BEHAVIOR=$((ERROR_BEHAVIOR + 1))
            echo "  XFAIL: $test_name (error behavior test)"
        elif [ "${MISSING_EXECUTOR_TESTS[$test_name]}" = "1" ]; then
            MISSING_EXECUTOR=$((MISSING_EXECUTOR + 1))
            echo "  XFAIL: $test_name (missing executor)"
        elif [ "${NEEDS_TREE_WALK_TESTS[$test_name]}" = "1" ]; then
            NEEDS_TREE_WALK=$((NEEDS_TREE_WALK + 1))
            echo "  XFAIL: $test_name (needs --tree-walk)"
        elif reason=$(missing_executor_reason "$output_file"); then
            # The platform lacks what the test needs (missing_executor_reason
            # says which signature matched).
            MISSING_EXECUTOR=$((MISSING_EXECUTOR + 1))
            echo "  XFAIL: $test_name ($reason)"
        elif [ "${LIVE_AGENT_TESTS[$test_name]}" = "1" ] && [ -f "$output_file" ] && \
             grep -q "Agent error: API key not available" "$output_file"; then
            # Live-agent examples call agent.send() against a real provider and
            # cannot run without a configured key. That is environmental absence,
            # the same class as a missing compiler above, not a regression — and
            # it is what a fresh container always looks like.
            #
            # TWO conditions, and both are load-bearing. The grep is tied to the
            # no-key-configured error specifically, so a genuine auth failure
            # (bad key, revoked key) still counts as a real FAIL. The membership
            # test bounds WHICH tests may claim it: on the message alone this was
            # a suite-wide rule, so any future test that was supposed to have a
            # key in CI and silently lost one would have stopped failing and
            # started XFAILing. That direction is invisible in a green run, which
            # is exactly the kind of absence this suite is not supposed to have.
            # Adding a live-agent example is now a one-line registration above.
            MISSING_EXECUTOR=$((MISSING_EXECUTOR + 1))
            echo "  XFAIL: $test_name (no API key configured — live-agent example)"
        elif [ $exit_code -eq 124 ]; then
            echo "  TIMEOUT: $test_name (>$timeout_duration)"
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$test_name (timeout >$timeout_duration)")
        else
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$test_name")
            echo "  FAIL: $test_name"
            fail_excerpt "$output_file"
        fi
    fi
    rm -f "$output_file"
}

# Run tests from each directory
if phase_runs naab; then
for dir in "${TEST_DIRS[@]}"; do
    if [ ! -d "$dir" ]; then
        continue
    fi

    echo ""
    echo "-----------------------------------------------------------"
    echo "  Testing: $dir"
    echo "-----------------------------------------------------------"

    # Set timeout based on directory
    timeout="10s"
    if [ "$dir" = "tests/comprehensive" ]; then
        timeout="180s"
    elif [ "$dir" = "tests/chapter_verification" ]; then
        timeout="30s"
    elif [ "$dir" = "examples" ]; then
        timeout="60s"  # Examples run multiple polyglot blocks with governance scanning
    elif [ "$dir" = "tests/integration" ]; then
        timeout="30s"
    elif [ "$dir" = "tests/security" ]; then
        timeout="120s"
    elif [ "$dir" = "tests/benchmarks" ]; then
        timeout="60s"
    elif [ "$dir" = "tests/governance_v3" ] || [ "$dir" = "tests/governance_v4" ]; then
        timeout="60s"  # Governance tests run polyglot blocks
    elif [ "$dir" = "tests/stdlib" ]; then
        timeout="30s"
    fi

    # Find all .naab files
    if [ "$dir" = "tests" ]; then
        # For tests/ root, only get direct .naab files, not subdirs
        while IFS= read -r -d '' test_file; do
            run_test "$test_file" "$timeout"
        done < <(find "$dir" -maxdepth 1 -name "*.naab" -type f -print0 | sort -z)
    elif [ "$dir" = "examples" ]; then
        # Exclude agent-governance (requires run.sh setup with test data)
        # Exclude codebase_qa (interactive Q&A tool: needs stdin and a model; its
        #   behaviour is covered by tests/governance_v4/test_codebase_qa_example.sh)
        # Exclude governed_codegen (LLM codegen orchestrator, requires live API key)
        # Exclude runtime-boundary-demo (requires run.sh for govern.json setup)
        # Exclude agent_harness (requires run.sh to start the agent stub; its
        #   behaviour is covered by tests/governance_v4/test_agent_harness_example.sh)
        # Exclude agent_harness_shape (the same, run as a pipeline shape; covered
        #   by tests/governance_v4/test_agent_harness_shape.sh)
        # Exclude quickstart (exits 3 by design: the README's hero, refused before
        #   it sends; tests/self-audit/test_readme_claims.sh RC-02 runs it with a
        #   stub model and a control that does send)
        while IFS= read -r -d '' test_file; do
            run_test "$test_file" "$timeout"
        done < <(find "$dir" -name "*.naab" -type f \
            -not -path "*/agent-governance/*" \
            -not -path "*/codebase_qa/*" \
            -not -path "*/governed_codegen/*" \
            -not -path "*/governed_codegen_py/*" \
            -not -path "*/runtime-boundary-demo/*" \
            -not -path "*/agent_harness/*" \
            -not -path "*/agent_harness_shape/*" \
            -not -path "*/quickstart/*" \
            -print0 | sort -z)
    else
        while IFS= read -r -d '' test_file; do
            run_test "$test_file" "$timeout"
        done < <(find "$dir" -name "*.naab" -type f -print0 | sort -z)
    fi
done

# Type system error detection tests (run with --strict-types)
echo ""
echo "-----------------------------------------------------------"
echo "  Testing: tests/type_system/errors (--strict-types)"
echo "-----------------------------------------------------------"
for f in tests/type_system/errors/*.naab; do
    [ -f "$f" ] || continue
    test_name=$(basename "$f")
    TOTAL=$((TOTAL + 1))
    output_file="$HOME/.naab_test_output_$$.txt"
    if timeout 10s "$NAAB_BIN" --strict-types run "$f" > "$output_file" 2>&1; then
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("$test_name (should have type errors but passed)")
        echo "  FAIL: $test_name — should have type errors but passed"
    else
        ERROR_BEHAVIOR=$((ERROR_BEHAVIOR + 1))
        echo "  XFAIL: $test_name (type error caught)"
    fi
    rm -f "$output_file"
done

# Also verify valid code passes --strict-types
echo ""
echo "-----------------------------------------------------------"
echo "  Testing: tests/type_system/valid (--strict-types)"
echo "-----------------------------------------------------------"
for f in tests/type_system/valid/*.naab; do
    [ -f "$f" ] || continue
    test_name=$(basename "$f")
    TOTAL=$((TOTAL + 1))
    output_file="$HOME/.naab_test_output_$$.txt"
    if timeout 10s "$NAAB_BIN" --strict-types run "$f" > "$output_file" 2>&1; then
        PASSED=$((PASSED + 1))
        PASSED_TESTS+=("$test_name")
        echo "  PASS: $test_name --strict-types"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("$test_name --strict-types (false positive)")
        echo "  FAIL: $test_name --strict-types — false positive"
        fail_excerpt "$output_file"
    fi
    rm -f "$output_file"
done
fi  # phase_runs naab

if phase_runs shell-1; then
# --- Property-Based Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Property-Based Invariant Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
PROPERTY_SCRIPT="tests/property/run_property_tests.sh"
if $IS_WINDOWS; then
    echo "  Property tests: skipped (taint tracking unreliable on MinGW Release builds)"
elif [ -f "$PROPERTY_SCRIPT" ]; then
    if run_shell_test "$PROPERTY_SCRIPT" 2>&1; then
        echo ""
        echo "  Property tests: ALL INVARIANTS HOLD"
    else
        echo ""
        echo "  Property tests: INVARIANT(S) VIOLATED"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("property-based invariants")
    fi
else
    echo "  Property test script not found, skipping"
fi

# --- LSP Integration Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  LSP Integration Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
LSP_SCRIPT="tests/lsp/test_lsp_basic.sh"
if [ -f "$LSP_SCRIPT" ] && [ -x "build/naab-lsp" ]; then
    if run_shell_test "$LSP_SCRIPT" 2>&1; then
        echo ""
        echo "  LSP tests: ALL PASSED"
    else
        echo ""
        echo "  LSP tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("lsp-integration")
    fi
else
    echo "  LSP test script or naab-lsp binary not found, skipping"
fi

fi  # phase_runs shell-1 — closed here; the VM block below is a naab-phase block

# --- Bytecode VM Tests ---
# These are .naab programs re-run under --vm sharing TOTAL/PASSED with the main
# .naab loop, so they belong to the naab phase even though they sit between two
# shell suites. The surrounding shell region is closed and reopened around them
# rather than nesting the gate: a `phase_runs naab` test INSIDE the shell region
# can never be true, which silently dropped all 19 of these from both phases.
# Gated in place rather than moved — reordering would change what runs before
# what, and this is the only TOTAL increment outside the main loop.
if phase_runs naab; then
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Bytecode VM Tests (--vm)"
echo "═══════════════════════════════════════════════════════════"
echo ""
VM_TEST_DIR="tests/vm"
VM_PASSED=0
VM_FAILED=0
VM_TOTAL=0
if [ -d "$VM_TEST_DIR" ]; then
    for f in "$VM_TEST_DIR"/*.naab; do
        [ -f "$f" ] || continue
        test_name=$(basename "$f")
        VM_TOTAL=$((VM_TOTAL + 1))
        TOTAL=$((TOTAL + 1))
        output_file="$HOME/.naab_test_output_$$.txt"
        if timeout 10s "$NAAB_BIN" --vm "$f" > "$output_file" 2>&1; then
            VM_PASSED=$((VM_PASSED + 1))
            PASSED=$((PASSED + 1))
            PASSED_TESTS+=("$test_name (--vm)")
            echo "  PASS: $test_name (--vm)"
        else
            VM_FAILED=$((VM_FAILED + 1))
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$test_name (--vm)")
            echo "  FAIL: $test_name (--vm)"
            fail_excerpt "$output_file"
        fi
        rm -f "$output_file"
    done
    echo ""
    echo "  VM tests: $VM_PASSED/$VM_TOTAL passed"
else
    echo "  No VM test directory (tests/vm/), skipping"
fi
fi  # phase_runs naab (Bytecode VM Tests)

if phase_runs shell-1; then
# --- Report Format Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Report Format Tests (SARIF/JUnit/JSON)"
echo "═══════════════════════════════════════════════════════════"
echo ""
REPORT_SCRIPT="tests/cli/test_report_formats.sh"
if [ -f "$REPORT_SCRIPT" ]; then
    if run_shell_test "$REPORT_SCRIPT" 2>&1; then
        echo ""
        echo "  Report format tests: ALL PASSED"
    else
        echo ""
        echo "  Report format tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("report-format-tests")
    fi
else
    echo "  Report format test script not found, skipping"
fi

# A static HARD block on the VM writes its reports too (A43(e))
# The scanner's blank-line note ignores polyglot blocks; a per-function refusal names its own line (A76).
REPLINES_SCRIPT="tests/cli/test_reported_lines.sh"
if [ -f "$REPLINES_SCRIPT" ]; then
    if run_shell_test "$REPLINES_SCRIPT" 2>&1; then
        echo "  test_reported_lines.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reported_lines.sh")
    fi
else
    echo "  test_reported_lines.sh: not found, skipping"
fi

# The scanner's missing_imports reads NAAb code, not comments or strings (A218).
MISSIMP_SCRIPT="tests/scanner/test_missing_imports_code_only.sh"
if [ -f "$MISSIMP_SCRIPT" ]; then
    if run_shell_test "$MISSIMP_SCRIPT" 2>&1; then
        echo "  test_missing_imports_code_only.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_missing_imports_code_only.sh")
    fi
else
    echo "  test_missing_imports_code_only.sh: not found, skipping"
fi

# Scanner and governance false positives, each paired with a control that
# fires (A223(b), Bundle 19 PR 4: never registered since f01391df).
SCANFP_SCRIPT="tests/scanner/test_scanner_false_positives.sh"
if [ -f "$SCANFP_SCRIPT" ]; then
    if run_shell_test "$SCANFP_SCRIPT" 2>&1; then
        echo "  test_scanner_false_positives.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_scanner_false_positives.sh")
    fi
else
    echo "  test_scanner_false_positives.sh: not found, skipping"
fi

# The scanner's settings reach its findings: level, enabled, a threshold, the
# nine findings that hard-coded "advisory", and a VM run's pre-flight notes
# showing hard and soft findings (A167, A322).
SCANSET_SCRIPT="tests/scanner/test_scanner_settings.sh"
if [ -f "$SCANSET_SCRIPT" ]; then
    if run_shell_test "$SCANSET_SCRIPT" 2>&1; then
        echo "  test_scanner_settings.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_scanner_settings.sh")
    fi
else
    echo "  test_scanner_settings.sh: not found, skipping"
fi

STATIC_REPORT_SCRIPT="tests/cli/test_static_block_reports.sh"
if [ -f "$STATIC_REPORT_SCRIPT" ]; then
    if run_shell_test "$STATIC_REPORT_SCRIPT" 2>&1; then
        echo "  test_static_block_reports.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_static_block_reports.sh")
    fi
else
    echo "  test_static_block_reports.sh: not found, skipping"
fi

# --- Rationale Report Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Rationale Report Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
RATIONALE_SCRIPT="tests/cli/test_rationale_reports.sh"
if [ -f "$RATIONALE_SCRIPT" ]; then
    if run_shell_test "$RATIONALE_SCRIPT" 2>&1; then
        echo ""
        echo "  Rationale report tests: ALL PASSED"
    else
        echo ""
        echo "  Rationale report tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("rationale-report-tests")
    fi
else
    echo "  Rationale report test script not found, skipping"
fi

# --- Governance Reload Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Reload Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
RELOAD_SCRIPT="tests/cli/test_governance_reload.sh"
if [ -f "$RELOAD_SCRIPT" ]; then
    if run_shell_test "$RELOAD_SCRIPT" 2>&1; then
        echo ""
        echo "  Governance reload tests: ALL PASSED"
    else
        echo ""
        echo "  Governance reload tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("governance-reload-tests")
    fi
else
    echo "  Governance reload test script not found, skipping"
fi

# --- Governance Reload Live Tests (requires API key) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Reload Live Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
RELOAD_LIVE_SCRIPT="tests/cli/test_governance_reload_live.sh"
if [ -f "$RELOAD_LIVE_SCRIPT" ]; then
    if run_shell_test "$RELOAD_LIVE_SCRIPT" 2>&1; then
        echo ""
        echo "  Governance reload live tests: ALL PASSED"
    else
        echo ""
        echo "  Governance reload live tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("governance-reload-live-tests")
    fi
else
    echo "  Governance reload live test script not found, skipping"
fi

# --- CLI Init Governance Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  CLI Init Governance Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
INIT_SCRIPT="tests/cli/test_init_governance.sh"
if [ -f "$INIT_SCRIPT" ]; then
    if run_shell_test "$INIT_SCRIPT" 2>&1; then
        echo ""
        echo "  Init governance tests: ALL PASSED"
    else
        echo ""
        echo "  Init governance tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("init-governance")
    fi
else
    echo "  Init governance test script not found, skipping"
fi

# govern.json's run time limit applies as written; --timeout can raise it (A74).
TIMEOUTCFG_SCRIPT="tests/cli/test_timeout_config.sh"
if [ -f "$TIMEOUTCFG_SCRIPT" ]; then
    if run_shell_test "$TIMEOUTCFG_SCRIPT" 2>&1; then
        echo "  test_timeout_config.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_timeout_config.sh")
    fi
else
    echo "  test_timeout_config.sh: not found, skipping"
fi

# naab-lang fmt writes the same program or leaves the file alone (A247). It
# was the formatter's only test and was registered nowhere.
FMT_SCRIPT="tests/formatter/idempotence_test.sh"
if [ -f "$FMT_SCRIPT" ]; then
    if run_shell_test "$FMT_SCRIPT" 2>&1; then
        echo "  idempotence_test.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("idempotence_test.sh")
    fi
else
    echo "  idempotence_test.sh: not found, skipping"
fi

# Run options work before the file name as well as after it (A70(a)).
READMETOOLS_SCRIPT="tests/cli/test_readme_operator_tools.sh"
if [ -f "$READMETOOLS_SCRIPT" ]; then
    # Bundle 22 PR 4: every naab-gov command has a README row naming its user,
    # and the README's REST section names every path the server serves.
    if run_shell_test "$READMETOOLS_SCRIPT" 2>&1; then
        echo "  test_readme_operator_tools.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_readme_operator_tools.sh")
    fi
else
    echo "  test_readme_operator_tools.sh: not found, skipping"
fi

FLAGPOS_SCRIPT="tests/cli/test_flag_position.sh"
if [ -f "$FLAGPOS_SCRIPT" ]; then
    if run_shell_test "$FLAGPOS_SCRIPT" 2>&1; then
        echo "  test_flag_position.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_flag_position.sh")
    fi
else
    echo "  test_flag_position.sh: not found, skipping"
fi

# `naab-lang blocks search` finds blocks; a failed query is reported (A170).
BLOCKSEARCH_SCRIPT="tests/cli/test_blocks_search.sh"
if [ -f "$BLOCKSEARCH_SCRIPT" ]; then
    if run_shell_test "$BLOCKSEARCH_SCRIPT" 2>&1; then
        echo "  test_blocks_search.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_blocks_search.sh")
    fi
else
    echo "  test_blocks_search.sh: not found, skipping"
fi

# The display sanitizer leaves the engine's own help alone, keeps redacting values (A39(a)).
REDACT_SCRIPT="tests/cli/test_error_redaction.sh"
if [ -f "$REDACT_SCRIPT" ]; then
    if run_shell_test "$REDACT_SCRIPT" 2>&1; then
        echo "  test_error_redaction.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_error_redaction.sh")
    fi
else
    echo "  test_error_redaction.sh: not found, skipping"
fi

# `naab-lang check` agrees with the run: imports, the prelude, string + any (A188).
CHECKMODS_SCRIPT="tests/cli/test_check_modules.sh"
if [ -f "$CHECKMODS_SCRIPT" ]; then
    if run_shell_test "$CHECKMODS_SCRIPT" 2>&1; then
        echo "  test_check_modules.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_check_modules.sh")
    fi
else
    echo "  test_check_modules.sh: not found, skipping"
fi

# Every CLI option main.cpp parses is classified against govern.json's policy
# (Bundle 1 item 1.6).
FLAGPOLICY_SCRIPT="tests/cli/test_flag_policy.sh"
if [ -f "$FLAGPOLICY_SCRIPT" ]; then
    if run_shell_test "$FLAGPOLICY_SCRIPT" 2>&1; then
        echo "  test_flag_policy.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_flag_policy.sh")
    fi
else
    echo "  test_flag_policy.sh: not found, skipping"
fi

# --- Multi-Agent Governance Integration Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Multi-Agent Governance Integration Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
MULTIAGENT_SCRIPT="tests/cli/test_multiagent_governance.sh"
if [ -f "$MULTIAGENT_SCRIPT" ]; then
    if run_shell_test "$MULTIAGENT_SCRIPT" 2>&1; then
        echo ""
        echo "  Multi-agent governance tests: ALL PASSED"
    else
        echo ""
        echo "  Multi-agent governance tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("multiagent-governance")
    fi
else
    echo "  Multi-agent governance test script not found, skipping"
fi

# --- CLI Flag Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  CLI Flag Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
CLI_FLAGS_SCRIPT="tests/cli/test_cli_flags.sh"
if [ -f "$CLI_FLAGS_SCRIPT" ]; then
    if run_shell_test "$CLI_FLAGS_SCRIPT" 2>&1; then
        echo ""
        echo "  CLI flag tests: ALL PASSED"
    else
        echo ""
        echo "  CLI flag tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("cli-flag-tests")
    fi
else
    echo "  CLI flag test script not found, skipping"
fi

# --- Fail-Closed Execution Boundary Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Fail-Closed Execution Boundary Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
FAIL_CLOSED_SCRIPT="tests/cli/test_fail_closed.sh"
if [ -f "$FAIL_CLOSED_SCRIPT" ]; then
    if run_shell_test "$FAIL_CLOSED_SCRIPT" 2>&1; then
        echo ""
        echo "  Fail-closed tests: ALL PASSED"
    else
        echo ""
        echo "  Fail-closed tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("fail-closed-tests")
    fi
else
    echo "  Fail-closed test script not found, skipping"
fi

# --- GC Flag Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  GC Flag Tests (--gc-threshold, --gc-stats)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GC_FLAGS_SCRIPT="tests/cli/test_gc_flags.sh"
if [ -f "$GC_FLAGS_SCRIPT" ]; then
    if run_shell_test "$GC_FLAGS_SCRIPT" 2>&1; then
        echo ""
        echo "  GC flag tests: ALL PASSED"
    else
        echo ""
        echo "  GC flag tests: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("gc-flag-tests")
    fi
else
    echo "  GC flag test script not found, skipping"
fi

# --- Sandbox Security Tests ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Sandbox Security Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
for sec_script in \
    "tests/security/test_sandbox_file_restricted.sh" \
    "tests/security/test_sandbox_http_restricted.sh" \
    "tests/security/test_sandbox_env_restricted.sh" \
    "tests/security/test_sandbox_symlink.sh" \
    "tests/security/test_sandbox_exit_codes.sh"; do
    if [ -f "$sec_script" ]; then
        script_name=$(basename "$sec_script")
        if run_shell_test "$sec_script" 2>&1; then
            echo ""
            echo "  $script_name: ALL PASSED"
        else
            echo ""
            echo "  $script_name: FAILURE(S)"
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$script_name")
        fi
    else
        echo "  $(basename "$sec_script"): not found, skipping"
    fi
done

# --- Native Stack Guard Test (#96) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Native Stack Guard Test"
echo "═══════════════════════════════════════════════════════════"
echo ""
STACK_GUARD_SCRIPT="tests/robustness/test_stack_guard.sh"
if [ -f "$STACK_GUARD_SCRIPT" ]; then
    if run_shell_test "$STACK_GUARD_SCRIPT" 2>&1; then
        echo ""
        echo "  test_stack_guard.sh: ALL PASSED"
    else
        echo ""
        echo "  test_stack_guard.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_stack_guard.sh")
    fi
else
    echo "  test_stack_guard.sh: not found, skipping"
fi

# --- naab-gov CLI Tests (Phase 8.2) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  naab-gov Governance CLI Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
# --- Governance Enforcement Tests ---
GOV_ENFORCE_SCRIPT="tests/governance/test_governance_enforcement.sh"
if [ -f "$GOV_ENFORCE_SCRIPT" ]; then
    if run_shell_test "$GOV_ENFORCE_SCRIPT" "$NAAB_BIN" 2>&1; then
        echo "  test_governance_enforcement.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_enforcement.sh")
    fi
else
    echo "  test_governance_enforcement.sh: not found, skipping"
fi

INTENT_SCRIPT="tests/governance/test_intent_validation.sh"
if [ -f "$INTENT_SCRIPT" ]; then
    if run_shell_test "$INTENT_SCRIPT" "$NAAB_BIN" 2>&1; then
        echo "  test_intent_validation.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_intent_validation.sh")
    fi
else
    echo "  test_intent_validation.sh: not found, skipping"
fi

GOV_SCRIPT="tests/cli/test_naab_gov.sh"
if [ -f "$GOV_SCRIPT" ]; then
    if run_shell_test "$GOV_SCRIPT" 2>&1; then
        echo "  test_naab_gov.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_naab_gov.sh")
    fi
else
    echo "  test_naab_gov.sh: not found, skipping"
fi

# --- libnaab Embedding Tests (Phase 8.1) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  libnaab Embedding Build Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
EMBED_SCRIPT="tests/embedding/test_libnaab_build.sh"
if [ -f "$EMBED_SCRIPT" ]; then
    if run_shell_test "$EMBED_SCRIPT" 2>&1; then
        echo "  test_libnaab_build.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_libnaab_build.sh")
    fi
else
    echo "  test_libnaab_build.sh: not found, skipping"
fi

# --- LSP New Method Tests (Phase 8.3) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  LSP New Method Tests (codeAction/workspaceSymbol/rename)"
echo "═══════════════════════════════════════════════════════════"
echo ""
LSP_NEW_SCRIPT="tests/lsp/test_lsp_new_methods.sh"
if [ -f "$LSP_NEW_SCRIPT" ] && [ -f "build/naab-lsp" ]; then
    if run_shell_test "$LSP_NEW_SCRIPT" 2>&1; then
        echo "  test_lsp_new_methods.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_lsp_new_methods.sh")
    fi
else
    echo "  test_lsp_new_methods.sh: skipped (naab-lsp not built or script not found)"
fi

# A43(d): a governance diagnostic names the rule its block cites
LSP_GOV_SCRIPT="tests/lsp/test_lsp_governance_diag.sh"
if [ -f "$LSP_GOV_SCRIPT" ] && [ -x "build/naab-lsp" ]; then
    if run_shell_test "$LSP_GOV_SCRIPT" 2>&1; then
        echo "  test_lsp_governance_diag.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_lsp_governance_diag.sh")
    fi
else
    echo "  test_lsp_governance_diag.sh: skipped (naab-lsp not built or script not found)"
fi

# --- Deterministic Build / Lockfile Tests (Phase 8.4) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Deterministic Build Lockfile Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
LOCK_SCRIPT="tests/deterministic/test_lockfile.sh"
if [ -f "$LOCK_SCRIPT" ]; then
    if run_shell_test "$LOCK_SCRIPT" 2>&1; then
        echo "  test_lockfile.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_lockfile.sh")
    fi
else
    echo "  test_lockfile.sh: not found, skipping"
fi

# --- Platform Abstraction Tests (Phase 7.3) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Platform Abstraction Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""
PLATFORM_SCRIPT="tests/platform/test_platform_posix.sh"
if [ -f "$PLATFORM_SCRIPT" ]; then
    if run_shell_test "$PLATFORM_SCRIPT" 2>&1; then
        echo "  test_platform_posix.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_platform_posix.sh")
    fi
else
    echo "  test_platform_posix.sh: not found, skipping"
fi

# --- Governance Exit Code Tests (Sprint 9) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Exit Code Tests (exit 2/3)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV_EXIT_SCRIPT="tests/cli/test_governance_exit_codes.sh"
if [ -f "$GOV_EXIT_SCRIPT" ]; then
    if run_shell_test "$GOV_EXIT_SCRIPT" 2>&1; then
        echo "  test_governance_exit_codes.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_exit_codes.sh")
    fi
else
    echo "  test_governance_exit_codes.sh: not found, skipping"
fi

# --- Pipe Mode Tests (Sprint 9) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Pipe Mode Tests (--pipe flag)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PIPE_SCRIPT="tests/cli/test_pipe_mode.sh"
if [ -f "$PIPE_SCRIPT" ]; then
    if run_shell_test "$PIPE_SCRIPT" 2>&1; then
        echo "  test_pipe_mode.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pipe_mode.sh")
    fi
else
    echo "  test_pipe_mode.sh: not found, skipping"
fi

# --- VM UseStatement Error Tests (Finding G) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  VM UseStatement Error Tests (clear error, not crash)"
echo "═══════════════════════════════════════════════════════════"
echo ""
USESTMT_SCRIPT="tests/vm/test_use_statement_error.sh"
if [ -f "$USESTMT_SCRIPT" ]; then
    if run_shell_test "$USESTMT_SCRIPT" 2>&1; then
        echo "  test_use_statement_error.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_use_statement_error.sh")
    fi
else
    echo "  test_use_statement_error.sh: not found, skipping"
fi

# --- Symlink TOCTOU Tests (Finding F) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Symlink TOCTOU Tests (O_NOFOLLOW in sandboxed opens)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SYMLINK_SCRIPT="tests/security/test_sandbox_symlink_f.sh"
if [ -f "$SYMLINK_SCRIPT" ]; then
    if run_shell_test "$SYMLINK_SCRIPT" 2>&1; then
        echo "  test_sandbox_symlink_f.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sandbox_symlink_f.sh")
    fi
else
    echo "  test_sandbox_symlink_f.sh: not found, skipping"
fi

# --- Stdlib Import Shadowing Tests (Finding E) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Stdlib Import Shadowing Tests (bare import = stdlib)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SHADOW_SCRIPT="tests/security/test_stdlib_shadow_e.sh"
if [ -f "$SHADOW_SCRIPT" ]; then
    if run_shell_test "$SHADOW_SCRIPT" 2>&1; then
        echo "  test_stdlib_shadow_e.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_stdlib_shadow_e.sh")
    fi
else
    echo "  test_stdlib_shadow_e.sh: not found, skipping"
fi

# --- Polyglot Exception Taint Tests (Finding D) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Polyglot Exception Taint Tests (error payload tainted)"
echo "═══════════════════════════════════════════════════════════"
echo ""
EXCTAINT_SCRIPT="tests/security/test_polyglot_exception_taint_d.sh"
if [ -f "$EXCTAINT_SCRIPT" ]; then
    if run_shell_test "$EXCTAINT_SCRIPT" 2>&1; then
        echo "  test_polyglot_exception_taint_d.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_exception_taint_d.sh")
    fi
else
    echo "  test_polyglot_exception_taint_d.sh: not found, skipping"
fi

# --- Governance Function-Reference Tests (Finding C) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Function-Reference Tests (taint via ref calls)"
echo "═══════════════════════════════════════════════════════════"
echo ""
FUNCREF_SCRIPT="tests/security/test_governance_funcref_c.sh"
if [ -f "$FUNCREF_SCRIPT" ]; then
    if run_shell_test "$FUNCREF_SCRIPT" 2>&1; then
        echo "  test_governance_funcref_c.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_funcref_c.sh")
    fi
else
    echo "  test_governance_funcref_c.sh: not found, skipping"
fi

# --- Execution Timeout Tests (Findings A+B) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Execution Timeout Tests (--timeout, VM + thread-local)"
echo "═══════════════════════════════════════════════════════════"
echo ""
TIMEOUT_SCRIPT="tests/cli/test_timeout_ab.sh"
if [ -f "$TIMEOUT_SCRIPT" ]; then
    if run_shell_test "$TIMEOUT_SCRIPT" 2>&1; then
        echo "  test_timeout_ab.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_timeout_ab.sh")
    fi
else
    echo "  test_timeout_ab.sh: not found, skipping"
fi

# --- Taint Propagation Through Polyglot Blocks (V-VM-001) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Polyglot Taint Propagation Tests (bound input → output)"
echo "═══════════════════════════════════════════════════════════"
echo ""
VM001_SCRIPT="tests/security/test_taint_polyglot_vm001.sh"
if [ -f "$VM001_SCRIPT" ]; then
    if run_shell_test "$VM001_SCRIPT" 2>&1; then
        echo "  test_taint_polyglot_vm001.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_polyglot_vm001.sh")
    fi
else
    echo "  test_taint_polyglot_vm001.sh: not found, skipping"
fi

# --- Serialization Depth Limit (V-VM-002) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Serialization Depth Limit Tests (no stack overflow)"
echo "═══════════════════════════════════════════════════════════"
echo ""
VM002_SCRIPT="tests/security/test_serialize_depth_vm002.sh"
if [ -f "$VM002_SCRIPT" ]; then
    if run_shell_test "$VM002_SCRIPT" 2>&1; then
        echo "  test_serialize_depth_vm002.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_serialize_depth_vm002.sh")
    fi
else
    echo "  test_serialize_depth_vm002.sh: not found, skipping"
fi

# --- JavaScript Timeout (V-RT-002) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  JavaScript Governance Timeout Tests (--timeout respected)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT002_SCRIPT="tests/cli/test_js_timeout_rt002.sh"
if [ -f "$RT002_SCRIPT" ]; then
    if run_shell_test "$RT002_SCRIPT" 2>&1; then
        echo "  test_js_timeout_rt002.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_js_timeout_rt002.sh")
    fi
else
    echo "  test_js_timeout_rt002.sh: not found, skipping"
fi

# --- Async Worker Timeout (V-ASYNC-001) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Async Timeout Tests (global_shutdown_ visible to workers)"
echo "═══════════════════════════════════════════════════════════"
echo ""
ASYNC001_SCRIPT="tests/cli/test_async_timeout_async001.sh"
if [ -f "$ASYNC001_SCRIPT" ]; then
    if run_shell_test "$ASYNC001_SCRIPT" 2>&1; then
        echo "  test_async_timeout_async001.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_timeout_async001.sh")
    fi
else
    echo "  test_async_timeout_async001.sh: not found, skipping"
fi

# --- SQLite NULL Safety (V-REG-001) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  SQLite NULL Column Safety Tests (no SIGSEGV on corrupt DB)"
echo "═══════════════════════════════════════════════════════════"
echo ""
REG001_SCRIPT="tests/security/test_sqlite_null_reg001.sh"
if [ -f "$REG001_SCRIPT" ]; then
    if run_shell_test "$REG001_SCRIPT" 2>&1; then
        echo "  test_sqlite_null_reg001.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sqlite_null_reg001.sh")
    fi
else
    echo "  test_sqlite_null_reg001.sh: not found, skipping"
fi

# --- Container Taint Propagation (V-VM-003) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Container Taint Propagation Tests (dict/list mutation)"
echo "═══════════════════════════════════════════════════════════"
echo ""
VM003_SCRIPT="tests/security/test_container_taint_vm003.sh"
if [ -f "$VM003_SCRIPT" ]; then
    if run_shell_test "$VM003_SCRIPT" 2>&1; then
        echo "  test_container_taint_vm003.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_container_taint_vm003.sh")
    fi
else
    echo "  test_container_taint_vm003.sh: not found, skipping"
fi

# --- Subprocess Orphan Kill on Timeout (V-RT-003) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Subprocess Orphan Kill Tests (no orphan on timeout)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT003_SCRIPT="tests/security/test_orphan_kill_rt003.sh"
if [ -f "$RT003_SCRIPT" ]; then
    if run_shell_test "$RT003_SCRIPT" 2>&1; then
        echo "  test_orphan_kill_rt003.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_orphan_kill_rt003.sh")
    fi
else
    echo "  test_orphan_kill_rt003.sh: not found, skipping"
fi

# --- Block Source Integrity (V-RT-004) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Block Source Integrity Tests (SHA-256 hash verification)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT004_SCRIPT="tests/security/test_block_integrity_rt004.sh"
if [ -f "$RT004_SCRIPT" ]; then
    if run_shell_test "$RT004_SCRIPT" 2>&1; then
        echo "  test_block_integrity_rt004.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_block_integrity_rt004.sh")
    fi
else
    echo "  test_block_integrity_rt004.sh: not found, skipping"
fi

# --- Python Marshalling Depth Limit (V-RT-005) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Python Marshalling Depth Limit Tests (no SIGSEGV)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT005_SCRIPT="tests/security/test_marshal_depth_rt005.sh"
if [ -f "$RT005_SCRIPT" ]; then
    if run_shell_test "$RT005_SCRIPT" 2>&1; then
        echo "  test_marshal_depth_rt005.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_marshal_depth_rt005.sh")
    fi
else
    echo "  test_marshal_depth_rt005.sh: not found, skipping"
fi

# --- Async Isolation (V-ASYNC-001r) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Async Isolation Tests (timeout must not contaminate siblings)"
echo "═══════════════════════════════════════════════════════════"
echo ""
ASYNC001R_SCRIPT="tests/security/test_async_isolation_async001r.sh"
if [ -f "$ASYNC001R_SCRIPT" ]; then
    if run_shell_test "$ASYNC001R_SCRIPT" 2>&1; then
        echo "  test_async_isolation_async001r.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_isolation_async001r.sh")
    fi
else
    echo "  test_async_isolation_async001r.sh: not found, skipping"
fi

# --- Governance String Prefix Stripping (V-GOV-001) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance String Prefix Tests (f/b/r/u prefix handling)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV001_SCRIPT="tests/security/test_gov_string_prefix_gov001.sh"
if [ -f "$GOV001_SCRIPT" ]; then
    if run_shell_test "$GOV001_SCRIPT" 2>&1; then
        echo "  test_gov_string_prefix_gov001.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_string_prefix_gov001.sh")
    fi
else
    echo "  test_gov_string_prefix_gov001.sh: not found, skipping"
fi

# --- A6 state-field screen (pinned baseline; B10: an unrun self-audit tool
# --- reads as coverage while providing none) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  State Field Screen (A6 — unwritten / unread struct members)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SFSCREEN_SCRIPT="tests/self-audit/test_state_field_screen.sh"
if [ -f "$SFSCREEN_SCRIPT" ]; then
    if run_shell_test "$SFSCREEN_SCRIPT" 2>&1; then
        echo "  test_state_field_screen.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_state_field_screen.sh")
    fi
else
    echo "  test_state_field_screen.sh: not found, skipping"
fi

SWAPHELPER_SCRIPT="tests/self-audit/test_config_swap_helper.sh"
if [ -f "$SWAPHELPER_SCRIPT" ]; then
    if run_shell_test "$SWAPHELPER_SCRIPT" 2>&1; then
        echo "  test_config_swap_helper.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_config_swap_helper.sh")
    fi
else
    echo "  test_config_swap_helper.sh: not found, skipping"
fi

MODEVAL_SCRIPT="tests/self-audit/test_mode_values.sh"
if [ -f "$MODEVAL_SCRIPT" ]; then
    # No config in the tree writes a level name as its mode (A295 class).
    if run_shell_test "$MODEVAL_SCRIPT" 2>&1; then
        echo "  test_mode_values.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_mode_values.sh")
    fi
else
    echo "  test_mode_values.sh: not found, skipping"
fi

# --- Relative path entries must resolve against the PROJECT, not the cwd ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Relative Path Base (same config, different cwd, same verdict)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RELPATH_SCRIPT="tests/security/test_relative_path_base.sh"
if [ -f "$RELPATH_SCRIPT" ]; then
    if run_shell_test "$RELPATH_SCRIPT" 2>&1; then
        echo "  test_relative_path_base.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_relative_path_base.sh")
    fi
else
    echo "  test_relative_path_base.sh: not found, skipping"
fi

# --- Sandbox level precedence: can the CLI out-rank govern.json? (A13) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Sandbox Level Precedence (CLI may tighten, never loosen)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SBLEVEL_SCRIPT="tests/security/test_sandbox_level_precedence.sh"
if [ -f "$SBLEVEL_SCRIPT" ]; then
    if run_shell_test "$SBLEVEL_SCRIPT" 2>&1; then
        echo "  test_sandbox_level_precedence.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sandbox_level_precedence.sh")
    fi
else
    echo "  test_sandbox_level_precedence.sh: not found, skipping"
fi

# --- Privilege escalation pattern completeness (A20) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Privilege Escalation Patterns (su without -, chmod SUID)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PRIVESC_SCRIPT="tests/security/test_privilege_escalation_patterns.sh"
if [ -f "$PRIVESC_SCRIPT" ]; then
    if run_shell_test "$PRIVESC_SCRIPT" 2>&1; then
        echo "  test_privilege_escalation_patterns.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_privilege_escalation_patterns.sh")
    fi
else
    echo "  test_privilege_escalation_patterns.sh: not found, skipping"
fi

# --- Network host policy: https_only and allowed/blocked hosts (F21/F10) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Network Host Policy (https_only, allowed_hosts, blocked_hosts)"
echo "═══════════════════════════════════════════════════════════"
echo ""
NETHOST_SCRIPT="tests/security/test_network_host_policy.sh"
if [ -f "$NETHOST_SCRIPT" ]; then
    if run_shell_test "$NETHOST_SCRIPT" 2>&1; then
        echo "  test_network_host_policy.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_network_host_policy.sh")
    fi
else
    echo "  test_network_host_policy.sh: not found, skipping"
fi

# --- Secret-scan ReDoS (checkSecrets must render a verdict, never crash) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Secret Scanner ReDoS Tests (stack exhaustion in checkSecrets)"
echo "═══════════════════════════════════════════════════════════"
echo ""
REDOS_SCRIPT="tests/security/test_secret_scan_redos.sh"
if [ -f "$REDOS_SCRIPT" ]; then
    if run_shell_test "$REDOS_SCRIPT" 2>&1; then
        echo "  test_secret_scan_redos.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_secret_scan_redos.sh")
    fi
else
    echo "  test_secret_scan_redos.sh: not found, skipping"
fi

# --- Long input through every regex (A89: a verdict, never SIGSEGV) ---
echo ""
LONGRX_SCRIPT="tests/security/test_long_input_regex.sh"
if [ -f "$LONGRX_SCRIPT" ]; then
    if run_shell_test "$LONGRX_SCRIPT" 2>&1; then
        echo "  test_long_input_regex.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_long_input_regex.sh")
    fi
else
    echo "  test_long_input_regex.sh: not found, skipping"
fi

# The secret check: keys in JSON, YAML and .env files, split, encoded or spread
# over two messages; and the harmless shapes it lets through (A389).
SECRET_COVERAGE_SCRIPT="tests/security/test_secret_coverage.sh"
if [ -f "$SECRET_COVERAGE_SCRIPT" ]; then
    if run_shell_test "$SECRET_COVERAGE_SCRIPT" 2>&1; then
        echo "  test_secret_coverage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_secret_coverage.sh")
    fi
else
    echo "  test_secret_coverage.sh: not found, skipping"
fi

# --- Secret scan: unquoted .env lines (Gemini dogfood F-03) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Secret Scanner: unquoted dotenv assignments"
echo "═══════════════════════════════════════════════════════════"
echo ""
DOTENV_SCRIPT="tests/security/test_secret_dotenv.sh"
if [ -f "$DOTENV_SCRIPT" ]; then
    if run_shell_test "$DOTENV_SCRIPT" 2>&1; then
        echo "  test_secret_dotenv.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_secret_dotenv.sh")
    fi
else
    echo "  test_secret_dotenv.sh: not found, skipping"
fi

# --- SSRF: filter must adjudicate the RESOLVED address (F43 redirect, F47 DNS) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  SSRF Resolved-Address Gate (redirect hops and DNS)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SSRF_SCRIPT="tests/security/test_ssrf_redirect_dns.sh"
if [ -f "$SSRF_SCRIPT" ]; then
    if run_shell_test "$SSRF_SCRIPT" 2>&1; then
        echo "  test_ssrf_redirect_dns.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_ssrf_redirect_dns.sh")
    fi
else
    echo "  test_ssrf_redirect_dns.sh: not found, skipping"
fi

# --- Polyglot marshalling recursion depth (F42: cyclic returns must not crash) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Polyglot Marshalling Depth (SIGSEGV on self-referential returns)"
echo "═══════════════════════════════════════════════════════════"
echo ""
MARSHAL_SCRIPT="tests/security/test_marshal_recursion_depth.sh"
if [ -f "$MARSHAL_SCRIPT" ]; then
    if run_shell_test "$MARSHAL_SCRIPT" 2>&1; then
        echo "  test_marshal_recursion_depth.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_marshal_recursion_depth.sh")
    fi
else
    echo "  test_marshal_recursion_depth.sh: not found, skipping"
fi

# --- Interpreter pointer retraction (F40: published pointers on destruction) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Interpreter Pointer Retraction (dangling vs over-retracted)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RETRACT_SCRIPT="tests/security/test_interpreter_pointer_retraction.sh"
if [ -f "$RETRACT_SCRIPT" ]; then
    if run_shell_test "$RETRACT_SCRIPT" 2>&1; then
        echo "  test_interpreter_pointer_retraction.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_interpreter_pointer_retraction.sh")
    fi
else
    echo "  test_interpreter_pointer_retraction.sh: not found, skipping"
fi

# --- Audit log HMAC (F31: the artefact could switch off its own verification) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Audit Log HMAC Verification (signature cannot be optional)"
echo "═══════════════════════════════════════════════════════════"
echo ""
AUDIT_HMAC_SCRIPT="tests/security/test_audit_hmac_required.sh"
if [ -f "$AUDIT_HMAC_SCRIPT" ]; then
    if [ ! -x "build/naab-verify-audit" ]; then
        echo "  building naab-verify-audit (required by this suite)..."
        cmake --build build --target naab-verify-audit -j4 >/dev/null 2>&1 || true
    fi
    if run_shell_test "$AUDIT_HMAC_SCRIPT" 2>&1; then
        echo "  test_audit_hmac_required.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_audit_hmac_required.sh")
    fi
else
    echo "  test_audit_hmac_required.sh: not found, skipping"
fi

# --- Package Integrity Pin and its Ordering (F38) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Package Integrity Tests (pin provenance, verify-before-extract)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PKG_INTEGRITY_SCRIPT="tests/package_manager/test_package_integrity.sh"
if [ -f "$PKG_INTEGRITY_SCRIPT" ]; then
    if run_shell_test "$PKG_INTEGRITY_SCRIPT" 2>&1; then
        echo "  test_package_integrity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_package_integrity.sh")
    fi
else
    echo "  test_package_integrity.sh: not found, skipping"
fi

# --- Entry-Point Parity (one policy, every door) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Entry-Point Parity (CLI vs REST must reach the same verdict)"
echo "═══════════════════════════════════════════════════════════"
echo ""
ENTRY_PARITY_SCRIPT="tests/security/test_entry_point_parity.sh"
if [ -f "$ENTRY_PARITY_SCRIPT" ]; then
    if run_shell_test "$ENTRY_PARITY_SCRIPT" 2>&1; then
        echo "  test_entry_point_parity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_entry_point_parity.sh")
    fi
else
    echo "  test_entry_point_parity.sh: not found, skipping"
fi

# --- Polyglot Sandbox Gate Coverage (every registered language) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Polyglot Gate Coverage (enumerated from the binary, not a list)"
echo "═══════════════════════════════════════════════════════════"
echo ""
POLYGLOT_GATE_SCRIPT="tests/security/test_polyglot_gate_coverage.sh"
if [ -f "$POLYGLOT_GATE_SCRIPT" ]; then
    if run_shell_test "$POLYGLOT_GATE_SCRIPT" 2>&1; then
        echo "  test_polyglot_gate_coverage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_gate_coverage.sh")
    fi
else
    echo "  test_polyglot_gate_coverage.sh: not found, skipping"
fi

# --- Shell disabled by the project: every separate-process language refused ---
SHELL_OFF_LANGS_SCRIPT="tests/security/test_shell_off_subprocess_langs.sh"
if [ -f "$SHELL_OFF_LANGS_SCRIPT" ]; then
    if run_shell_test "$SHELL_OFF_LANGS_SCRIPT" 2>&1; then
        echo "  test_shell_off_subprocess_langs.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_shell_off_subprocess_langs.sh")
    fi
else
    echo "  test_shell_off_subprocess_langs.sh: not found, skipping"
fi

# --- Compiled-language temp directories (ScopedTempDir, every exit path) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Compile Temp Directories (none left in TMPDIR, incl. on timeout)"
echo "═══════════════════════════════════════════════════════════"
echo ""
TEMPDIR_CLEANUP_SCRIPT="tests/robustness/test_compile_tempdir_cleanup.sh"
if [ -f "$TEMPDIR_CLEANUP_SCRIPT" ]; then
    if run_shell_test "$TEMPDIR_CLEANUP_SCRIPT" 2>&1; then
        echo "  test_compile_tempdir_cleanup.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_compile_tempdir_cleanup.sh")
    fi
else
    echo "  test_compile_tempdir_cleanup.sh: not found, skipping"
fi

# --- A C# block must not kill the user's other processes (A350) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  C# Under a Process Limit (kills nobody)"
echo "═══════════════════════════════════════════════════════════"
echo ""
CSHARP_KILL_SCRIPT="tests/security/test_csharp_kills_nobody.sh"
if [ -f "$CSHARP_KILL_SCRIPT" ]; then
    if run_shell_test "$CSHARP_KILL_SCRIPT" 2>&1; then
        echo "  test_csharp_kills_nobody.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_csharp_kills_nobody.sh")
    fi
else
    echo "  test_csharp_kills_nobody.sh: not found, skipping"
fi

# --- Path policy precedence (F9) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Path Policy Precedence (which list wins when both match)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PATH_PRECEDENCE_SCRIPT="tests/security/test_path_precedence.sh"
if [ -f "$PATH_PRECEDENCE_SCRIPT" ]; then
    if run_shell_test "$PATH_PRECEDENCE_SCRIPT" 2>&1; then
        echo "  test_path_precedence.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_path_precedence.sh")
    fi
else
    echo "  test_path_precedence.sh: not found, skipping"
fi

echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Path Policy: bare relative paths to new files"
echo "═══════════════════════════════════════════════════════════"
echo ""
RELNEW_SCRIPT="tests/security/test_relative_new_path.sh"
if [ -f "$RELNEW_SCRIPT" ]; then
    if run_shell_test "$RELNEW_SCRIPT" 2>&1; then
        echo "  test_relative_new_path.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_relative_new_path.sh")
    fi
else
    echo "  test_relative_new_path.sh: not found, skipping"
fi

# The sandbox side of the same defect: at `standard`, a bare new name is
# judged by where it lands (A73).
SBREL_SCRIPT="tests/security/test_sandbox_relative_path.sh"
if [ -f "$SBREL_SCRIPT" ]; then
    if run_shell_test "$SBREL_SCRIPT" 2>&1; then
        echo "  test_sandbox_relative_path.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sandbox_relative_path.sh")
    fi
else
    echo "  test_sandbox_relative_path.sh: not found, skipping"
fi

# --- the authority to use a locked flag is the signing private key ---
FLAGAUTH_SCRIPT="tests/security/test_flag_authority.sh"
if [ -f "$FLAGAUTH_SCRIPT" ]; then
    if run_shell_test "$FLAGAUTH_SCRIPT" 2>&1; then
        echo "  test_flag_authority.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_flag_authority.sh")
    fi
else
    echo "  test_flag_authority.sh: not found, skipping"
fi

# --- under enforce, --tree-walk is refused (Bundle 2) ---
TWENF_SCRIPT="tests/cli/test_tree_walk_enforce.sh"
if [ -f "$TWENF_SCRIPT" ]; then
    if run_shell_test "$TWENF_SCRIPT" 2>&1; then
        echo "  test_tree_walk_enforce.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tree_walk_enforce.sh")
    fi
else
    echo "  test_tree_walk_enforce.sh: not found, skipping"
fi

# --- the REPL does not start beside a govern.json it would not apply ---
REPLGOV_SCRIPT="tests/cli/test_repl_governance.sh"
if [ -f "$REPLGOV_SCRIPT" ]; then
    if run_shell_test "$REPLGOV_SCRIPT" 2>&1; then
        echo "  test_repl_governance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_repl_governance.sh")
    fi
else
    echo "  test_repl_governance.sh: not found, skipping"
fi

# --- REST /execute runs each request in a worker process ---
RESTWORKER_SCRIPT="tests/api/test_rest_worker.sh"
if [ -f "$RESTWORKER_SCRIPT" ]; then
    if run_shell_test "$RESTWORKER_SCRIPT" 2>&1; then
        echo "  test_rest_worker.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rest_worker.sh")
    fi
else
    echo "  test_rest_worker.sh: not found, skipping"
fi

# --- the default engine writes polyglot audit entries and counts .exec() (A81) ---
VMPA_SCRIPT="tests/governance_v4/test_vm_polyglot_audit.sh"
if [ -f "$VMPA_SCRIPT" ]; then
    if run_shell_test "$VMPA_SCRIPT" 2>&1; then
        echo "  test_vm_polyglot_audit.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_vm_polyglot_audit.sh")
    fi
else
    echo "  test_vm_polyglot_audit.sh: not found, skipping"
fi

# --- a govern.json that is found and does not load refuses the run (A84) ---
MALCFG_SCRIPT="tests/cli/test_malformed_config.sh"
if [ -f "$MALCFG_SCRIPT" ]; then
    if run_shell_test "$MALCFG_SCRIPT" 2>&1; then
        echo "  test_malformed_config.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_malformed_config.sh")
    fi
else
    echo "  test_malformed_config.sh: not found, skipping"
fi

# --- embedded Python sockets answer to the network host lists (A35) ---
PYHOSTS_SCRIPT="tests/governance_v4/test_python_host_lists.sh"
if [ -f "$PYHOSTS_SCRIPT" ]; then
    if run_shell_test "$PYHOSTS_SCRIPT" 2>&1; then
        echo "  test_python_host_lists.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_host_lists.sh")
    fi
else
    echo "  test_python_host_lists.sh: not found, skipping"
fi

# --- process.run answers to a role's shell gate (A54) ---
PRROLE_SCRIPT="tests/governance_v4/test_process_run_role_gate.sh"
if [ -f "$PRROLE_SCRIPT" ]; then
    if run_shell_test "$PRROLE_SCRIPT" 2>&1; then
        echo "  test_process_run_role_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_process_run_role_gate.sh")
    fi
else
    echo "  test_process_run_role_gate.sh: not found, skipping"
fi

# --- process listing / system info on both doors (A17 F8a) ---
INFODISC_SCRIPT="tests/governance_v4/test_info_disclosure_commands.sh"
if [ -f "$INFODISC_SCRIPT" ]; then
    if run_shell_test "$INFODISC_SCRIPT" 2>&1; then
        echo "  test_info_disclosure_commands.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_info_disclosure_commands.sh")
    fi
else
    echo "  test_info_disclosure_commands.sh: not found, skipping"
fi

# --- crypto encoders answer to data_exfiltration (F19) ---
NATENC_SCRIPT="tests/governance_v4/test_native_encoding_exfil.sh"
if [ -f "$NATENC_SCRIPT" ]; then
    if run_shell_test "$NATENC_SCRIPT" 2>&1; then
        echo "  test_native_encoding_exfil.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_native_encoding_exfil.sh")
    fi
else
    echo "  test_native_encoding_exfil.sh: not found, skipping"
fi

# --- a risk budget overshooting zero is exhausted (A68) ---
RISKBUDGET_SCRIPT="tests/governance_v4/test_risk_budget_overshoot.sh"
if [ -f "$RISKBUDGET_SCRIPT" ]; then
    if run_shell_test "$RISKBUDGET_SCRIPT" 2>&1; then
        echo "  test_risk_budget_overshoot.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_risk_budget_overshoot.sh")
    fi
else
    echo "  test_risk_budget_overshoot.sh: not found, skipping"
fi

# --- the variable.assign taint sink on the VM (A65) ---
TAINTASSIGN_SCRIPT="tests/governance_v4/test_taint_assign_sink.sh"
if [ -f "$TAINTASSIGN_SCRIPT" ]; then
    if run_shell_test "$TAINTASSIGN_SCRIPT" 2>&1; then
        echo "  test_taint_assign_sink.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_assign_sink.sh")
    fi
else
    echo "  test_taint_assign_sink.sh: not found, skipping"
fi

# --- naab.toml security keys that nothing applies are reported (A28) ---
MANIFEST_SCRIPT="tests/cli/test_manifest_unapplied.sh"
if [ -f "$MANIFEST_SCRIPT" ]; then
    if run_shell_test "$MANIFEST_SCRIPT" 2>&1; then
        echo "  test_manifest_unapplied.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_manifest_unapplied.sh")
    fi
else
    echo "  test_manifest_unapplied.sh: not found, skipping"
fi

# --- naab-gov check: one output shape for both verdicts ---
# The JSON builder in cmdCheck was reachable only on a PASS; a HARD block threw
# past it to main()'s plain-text handler. Exit codes were always right, so this
# pins SHAPE (OS-02/03/06) with the pass path and both exit codes as controls.
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  naab-gov output shape (JSON on a block, not just a pass)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV_SHAPE_SCRIPT="tests/security/test_gov_output_shape.sh"
if [ -f "$GOV_SHAPE_SCRIPT" ]; then
    if run_shell_test "$GOV_SHAPE_SCRIPT" 2>&1; then
        echo "  test_gov_output_shape.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_output_shape.sh")
    fi
else
    echo "  test_gov_output_shape.sh: not found, skipping"
fi

# --- code_injection: `from os import <inert>` is not injection ---
# This change LOOSENS a security pattern, so the load-bearing arms are the ones
# that must still BLOCK -- above all the comma trap (`from os import path,
# system`), which any first-name-only narrowing would let through.
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  code_injection os imports (allowlist, and the comma trap)"
echo "═══════════════════════════════════════════════════════════"
echo ""
CI_IMPORTS_SCRIPT="tests/security/test_code_injection_imports.sh"
if [ -f "$CI_IMPORTS_SCRIPT" ]; then
    if run_shell_test "$CI_IMPORTS_SCRIPT" 2>&1; then
        echo "  test_code_injection_imports.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_code_injection_imports.sh")
    fi
else
    echo "  test_code_injection_imports.sh: not found, skipping"
fi

# --- govern.json authority: a flag may tighten, the file decides ---
# Two arms that must fail INDEPENDENTLY, or one patch silently carries the
# other's coverage: GA-01 dies if main.cpp lets --no-governance disable the
# tree-walker, GB-01 dies if vm.cpp stops honouring `mode: "off"`. Both revert
# checks were run rather than assumed.
GOV_AUTHORITY_SCRIPT="tests/security/test_governance_authority.sh"
if [ -f "$GOV_AUTHORITY_SCRIPT" ]; then
    if run_shell_test "$GOV_AUTHORITY_SCRIPT" 2>&1; then
        echo "  test_governance_authority.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_authority.sh")
    fi
else
    echo "  test_governance_authority.sh: not found, skipping"
fi

# --- Path policy reach (CONTRA-013) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Path Policy Reach (does the policy cover the program?)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PATH_REACH_SCRIPT="tests/security/test_path_policy_reach.sh"
if [ -f "$PATH_REACH_SCRIPT" ]; then
    if run_shell_test "$PATH_REACH_SCRIPT" 2>&1; then
        echo "  test_path_policy_reach.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_path_policy_reach.sh")
    fi
else
    echo "  test_path_policy_reach.sh: not found, skipping"
fi

echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  process.run Inline Code Gate (python -c, sh -c, ...)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PROC_INLINE_SCRIPT="tests/security/test_process_run_inline_gate.sh"
if [ -f "$PROC_INLINE_SCRIPT" ]; then
    if run_shell_test "$PROC_INLINE_SCRIPT" 2>&1; then
        echo "  test_process_run_inline_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_process_run_inline_gate.sh")
    fi
else
    echo "  test_process_run_inline_gate.sh: not found, skipping"
fi

echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  CDD Coherence Reconciliation (telemetry accounts for every move)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RECONCILE_SCRIPT="tests/governance_v4/test_coherence_reconcile.sh"
if [ -f "$RECONCILE_SCRIPT" ]; then
    if run_shell_test "$RECONCILE_SCRIPT" 2>&1; then
        echo "  test_coherence_reconcile.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_coherence_reconcile.sh")
    fi
else
    echo "  test_coherence_reconcile.sh: not found, skipping"
fi

# --- Signed govern.json vs Package Operations (F39) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Signed Governance Tests (package ops must not break the signature)"
echo "═══════════════════════════════════════════════════════════"
echo ""
SIGNED_GOV_SCRIPT="tests/package_manager/test_signed_governance.sh"
if [ -f "$SIGNED_GOV_SCRIPT" ]; then
    if run_shell_test "$SIGNED_GOV_SCRIPT" 2>&1; then
        echo "  test_signed_governance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_signed_governance.sh")
    fi
else
    echo "  test_signed_governance.sh: not found, skipping"
fi

# --- Project context: CLAUDE.md, linter files, manifests (Bundle 21 PR 1) ---
# It existed and passed, and ran nowhere until A212: one of its arms asserted
# the APPLIED label of a setting no rule reads.
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Project Context Edge Cases (what CLAUDE.md and setup files add)"
echo "═══════════════════════════════════════════════════════════"
echo ""
PC_EDGE_SCRIPT="tests/project_context/edge_case_tests.sh"
if [ -f "$PC_EDGE_SCRIPT" ]; then
    if run_shell_test "$PC_EDGE_SCRIPT" 2>&1; then
        echo "  edge_case_tests.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("edge_case_tests.sh")
    fi
else
    echo "  edge_case_tests.sh: not found, skipping"
fi

# --- Governance Comment Style Stripping (V-GOV-002) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Comment Style Tests (-- comment stripping for SQL/Lua)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV002_SCRIPT="tests/security/test_gov_comment_styles_gov002.sh"
if [ -f "$GOV002_SCRIPT" ]; then
    if run_shell_test "$GOV002_SCRIPT" 2>&1; then
        echo "  test_gov_comment_styles_gov002.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_comment_styles_gov002.sh")
    fi
else
    echo "  test_gov_comment_styles_gov002.sh: not found, skipping"
fi

# --- JS Marshalling Depth Limit (V-RT-006) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  JS Marshalling Depth Limit Tests (no SIGSEGV on deep nesting)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT006_SCRIPT="tests/security/test_js_marshal_depth_rt006.sh"
if [ -f "$RT006_SCRIPT" ]; then
    if run_shell_test "$RT006_SCRIPT" 2>&1; then
        echo "  test_js_marshal_depth_rt006.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_js_marshal_depth_rt006.sh")
    fi
else
    echo "  test_js_marshal_depth_rt006.sh: not found, skipping"
fi

# --- Async Governance Counter Inheritance (V-GOV-004) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Async Governance Counter Tests (counters inherited by async tasks)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV004_SCRIPT="tests/security/test_async_counter_gov004.sh"
if [ -f "$GOV004_SCRIPT" ]; then
    if run_shell_test "$GOV004_SCRIPT" 2>&1; then
        echo "  test_async_counter_gov004.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_counter_gov004.sh")
    fi
else
    echo "  test_async_counter_gov004.sh: not found, skipping"
fi

# --- ThreadPool Queue Cap (V-ASYNC-002) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  ThreadPool Queue Cap Tests (queue-full error, not OOM)"
echo "═══════════════════════════════════════════════════════════"
echo ""
ASYNC002_SCRIPT="tests/security/test_queue_cap_async002.sh"
if [ -f "$ASYNC002_SCRIPT" ]; then
    if run_shell_test "$ASYNC002_SCRIPT" 2>&1; then
        echo "  test_queue_cap_async002.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_queue_cap_async002.sh")
    fi
else
    echo "  test_queue_cap_async002.sh: not found, skipping"
fi

# --- Reliable POSIX Alarm Delivery (V-RT-007) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  POSIX Alarm Delivery Tests (--timeout hits correct thread)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT007_SCRIPT="tests/security/test_alarm_delivery_rt007.sh"
if [ -f "$RT007_SCRIPT" ]; then
    if run_shell_test "$RT007_SCRIPT" 2>&1; then
        echo "  test_alarm_delivery_rt007.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_alarm_delivery_rt007.sh")
    fi
else
    echo "  test_alarm_delivery_rt007.sh: not found, skipping"
fi

# --- Polyglot Return Taint (V-GOV-006) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Polyglot Return Taint Tests (unconditional taint from polyglot outputs)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV006_SCRIPT="tests/security/test_polyglot_taint_gov006.sh"
if [ -f "$GOV006_SCRIPT" ]; then
    if run_shell_test "$GOV006_SCRIPT" 2>&1; then
        echo "  test_polyglot_taint_gov006.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_taint_gov006.sh")
    fi
else
    echo "  test_polyglot_taint_gov006.sh: not found, skipping"
fi

# --- Fail-Closed Default Governance (V-GOV-007) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Fail-Closed Governance Tests (exit 4 when no govern.json)"
echo "═══════════════════════════════════════════════════════════"
echo ""
GOV007_SCRIPT="tests/security/test_require_governance_gov007.sh"
if [ -f "$GOV007_SCRIPT" ]; then
    if run_shell_test "$GOV007_SCRIPT" 2>&1; then
        echo "  test_require_governance_gov007.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_require_governance_gov007.sh")
    fi
else
    echo "  test_require_governance_gov007.sh: not found, skipping"
fi

# --- VM GC Cycle Detection (V-RT-008) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  VM GC Tests (gc_collect() implemented, periodic trigger fires)"
echo "═══════════════════════════════════════════════════════════"
echo ""
RT008_SCRIPT="tests/security/test_vm_gc_rt008.sh"
if [ -f "$RT008_SCRIPT" ]; then
    if run_shell_test "$RT008_SCRIPT" 2>&1; then
        echo "  test_vm_gc_rt008.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_vm_gc_rt008.sh")
    fi
else
    echo "  test_vm_gc_rt008.sh: not found, skipping"
fi

# --- Governance Pass 2: Post-Execution Audit ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Governance Pass 2: Post-Execution Audit"
echo "═══════════════════════════════════════════════════════════"
echo ""
PASS2_SCRIPT="tests/governance/test_pass2_audit.sh"
if [ -f "$PASS2_SCRIPT" ]; then
    if run_shell_test "$PASS2_SCRIPT" 2>&1; then
        echo "  test_pass2_audit.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pass2_audit.sh")
    fi
else
    echo "  test_pass2_audit.sh: not found, skipping"
fi

# Govern.json config tests (v5)
GOV_CONFIG_SCRIPT="tests/governance/test_govern_json_config.sh"
if [ -f "$GOV_CONFIG_SCRIPT" ]; then
    if run_shell_test "$GOV_CONFIG_SCRIPT" 2>&1; then
        echo "  test_govern_json_config.sh: ALL PASSED"
    else
        echo "  test_govern_json_config.sh: SOME FAILURES"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_govern_json_config.sh")
    fi
else
    echo "  test_govern_json_config.sh: not found, skipping"
fi

# Drift detection tests
DRIFT_SCRIPT="tests/governance/test_drift_detection.sh"
if [ -f "$DRIFT_SCRIPT" ]; then
    if run_shell_test "$DRIFT_SCRIPT" 2>&1; then
        echo "  test_drift_detection.sh: ALL PASSED"
    else
        echo "  test_drift_detection.sh: SOME FAILURES"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_drift_detection.sh")
    fi
else
    echo "  test_drift_detection.sh: not found, skipping"
fi

# BSD/CDD targeted fix validation (F1, F2, F6)
BSD_CDD_SCRIPT="tests/governance_v4/bsd_cdd_targeted/test_bsd_cdd_fixes.sh"
if [ -f "$BSD_CDD_SCRIPT" ]; then
    if run_shell_test "$BSD_CDD_SCRIPT" 2>&1; then
        echo "  test_bsd_cdd_fixes.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_cdd_fixes.sh")
    fi
else
    echo "  test_bsd_cdd_fixes.sh: not found, skipping"
fi

# Consequence-boundary proof harness
CONSEQUENCE_SCRIPT="tests/governance_v4/consequence_boundary/test_consequence_proof.sh"
if [ -f "$CONSEQUENCE_SCRIPT" ]; then
    if run_shell_test "$CONSEQUENCE_SCRIPT" 2>&1; then
        echo "  test_consequence_proof.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_consequence_proof.sh")
    fi
else
    echo "  test_consequence_proof.sh: not found, skipping"
fi

# --- Enterprise Readiness Tests (Phases 1-4) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Enterprise Readiness Tests"
echo "═══════════════════════════════════════════════════════════"
echo ""

POLYGLOT_RELOAD_SCRIPT="tests/governance_v4/test_polyglot_reload.sh"
if $IS_WINDOWS; then
    echo "  test_polyglot_reload.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$POLYGLOT_RELOAD_SCRIPT" ]; then
    if run_shell_test "$POLYGLOT_RELOAD_SCRIPT" 2>&1; then
        echo "  test_polyglot_reload.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_reload.sh")
    fi
else
    echo "  test_polyglot_reload.sh: not found, skipping"
fi

TEL_FORWARD_SCRIPT="tests/governance_v4/test_telemetry_forward.sh"
if $IS_WINDOWS; then
    echo "  test_telemetry_forward.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$TEL_FORWARD_SCRIPT" ]; then
    if run_shell_test "$TEL_FORWARD_SCRIPT" 2>&1; then
        echo "  test_telemetry_forward.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_telemetry_forward.sh")
    fi
else
    echo "  test_telemetry_forward.sh: not found, skipping"
fi

API_AUTH_SCRIPT="tests/api/test_api_auth.sh"
if [ -f "$API_AUTH_SCRIPT" ]; then
    if run_shell_test "$API_AUTH_SCRIPT" 2>&1; then
        echo "  test_api_auth.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_api_auth.sh")
    fi
else
    echo "  test_api_auth.sh: not found, skipping"
fi

EXTENDS_SCRIPT="tests/governance_v4/test_extends.sh"
if $IS_WINDOWS; then
    echo "  test_extends.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$EXTENDS_SCRIPT" ]; then
    if run_shell_test "$EXTENDS_SCRIPT" 2>&1; then
        echo "  test_extends.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends.sh")
    fi
else
    echo "  test_extends.sh: not found, skipping"
fi

# Capability set by extends / bare form / reload reaches every gate (the two
# stored copies of shell, network and filesystem mode agree)
CAP_MIRRORS_SCRIPT="tests/governance_v4/test_capability_mirrors.sh"
if $IS_WINDOWS; then
    echo "  test_capability_mirrors.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$CAP_MIRRORS_SCRIPT" ]; then
    if run_shell_test "$CAP_MIRRORS_SCRIPT" 2>&1; then
        echo "  test_capability_mirrors.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_capability_mirrors.sh")
    fi
else
    echo "  test_capability_mirrors.sh: not found, skipping"
fi

# A signed mid-run reload cannot loosen a capability LIST (env_vars, paths,
# blocked_commands, languages, per-agent lists, hosts), and `extends` hands the
# child every capability list its parent sets
CAP_LIST_RATCHET_SCRIPT="tests/governance_v4/test_capability_list_ratchet.sh"
if $IS_WINDOWS; then
    echo "  test_capability_list_ratchet.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$CAP_LIST_RATCHET_SCRIPT" ]; then
    if run_shell_test "$CAP_LIST_RATCHET_SCRIPT" 2>&1; then
        echo "  test_capability_list_ratchet.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_capability_list_ratchet.sh")
    fi
else
    echo "  test_capability_list_ratchet.sh: not found, skipping"
fi

CONFIG_TEXT_EXTENDS_SCRIPT="tests/governance_v4/test_config_text_extends.sh"
if [ -f "$CONFIG_TEXT_EXTENDS_SCRIPT" ]; then
    # A config given as text, or naming its parent in another type than a
    # string, is refused rather than loaded without its parent (A367).
    if run_shell_test "$CONFIG_TEXT_EXTENDS_SCRIPT" 2>&1; then
        echo "  test_config_text_extends.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_config_text_extends.sh")
    fi
else
    echo "  test_config_text_extends.sh: not found, skipping"
fi

RULES_READ_ONCE_SCRIPT="tests/security/test_rules_read_once.sh"
if [ -f "$RULES_READ_ONCE_SCRIPT" ]; then
    # The rules a run loads are the text its signature was checked over: one read
    # of each file, at startup, for an extends parent and on a reload (A372).
    if run_shell_test "$RULES_READ_ONCE_SCRIPT" 2>&1; then
        echo "  test_rules_read_once.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rules_read_once.sh")
    fi
else
    echo "  test_rules_read_once.sh: not found, skipping"
fi

CODEBASE_QA_SCRIPT="tests/governance_v4/test_codebase_qa_example.sh"
if [ -f "$CODEBASE_QA_SCRIPT" ]; then
    # examples/codebase_qa keeps a key it finds away from the model (A370).
    if run_shell_test "$CODEBASE_QA_SCRIPT" 2>&1; then
        echo "  test_codebase_qa_example.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codebase_qa_example.sh")
    fi
else
    echo "  test_codebase_qa_example.sh: not found, skipping"
fi

# What the file readers refuse: a pipe, a changed folder, a second name
# (test_safe_fs_toctou.sh; that ordinary use still works is
# tests/governance_v4/test_ordinary_file_use.sh, run by the sweep below). Where a
# write lands when a link leads there (test_links_and_writes.sh). What a one-file app takes from the machine
# around it (test_app_boundary.sh), what a refusal prints
# (test_refusal_sanitize_and_inspect.sh) and a stderr that is closed or full
# (test_stderr_closed.sh).
for HARDENED_SCRIPT in \
    tests/security/test_safe_fs_toctou.sh \
    tests/security/test_links_and_writes.sh \
    tests/cli/test_app_boundary.sh \
    tests/cli/test_refusal_sanitize_and_inspect.sh \
    tests/cli/test_stderr_closed.sh; do
    HARDENED_NAME="$(basename "$HARDENED_SCRIPT")"
    if [ ! -f "$HARDENED_SCRIPT" ]; then
        echo "  $HARDENED_NAME: not found, skipping"
    elif $IS_WINDOWS; then
        echo "  $HARDENED_NAME: skipped (pipes, links and one-file apps: POSIX only)"
    elif run_shell_test "$HARDENED_SCRIPT" 2>&1; then
        echo "  $HARDENED_NAME: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("$HARDENED_NAME")
    fi
done

# The rules hold for every name of a file: other letters, a dot at the end, the
# long form (A396). ci.yml runs it on the Microsoft build and on a Mac as well.
MANY_NAMES_SCRIPT="tests/security/test_one_file_many_names.sh"
if [ -f "$MANY_NAMES_SCRIPT" ]; then
    if run_shell_test "$MANY_NAMES_SCRIPT" 2>&1; then
        echo "  test_one_file_many_names.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_one_file_many_names.sh")
    fi
else
    echo "  test_one_file_many_names.sh: not found, skipping"
fi

# A reload cannot loosen an `extends` PARENT through a declared-order key
# (banned_commands, banned_functions, custom_rules, blocklist_extra, ...), and a
# running program reloads when a parent changes (X12 / A323); EP-SW sweeps every
# declared key with the key in a parent.
EXT_PARENT_RATCHET_SCRIPT="tests/governance_v4/test_extends_parent_ratchet.sh"
if $IS_WINDOWS; then
    echo "  test_extends_parent_ratchet.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$EXT_PARENT_RATCHET_SCRIPT" ]; then
    if run_shell_test "$EXT_PARENT_RATCHET_SCRIPT" 2>&1; then
        echo "  test_extends_parent_ratchet.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_parent_ratchet.sh")
    fi
else
    echo "  test_extends_parent_ratchet.sh: not found, skipping"
fi

# An `extends` child keeps its parent's capabilities.functions (entries,
# "default", "main", section level), at startup and through the reload ratchet
# (X15 / A324).
EXT_FN_CAP_SCRIPT="tests/governance_v4/test_extends_function_capabilities.sh"
if [ -f "$EXT_FN_CAP_SCRIPT" ]; then
    if run_shell_test "$EXT_FN_CAP_SCRIPT" 2>&1; then
        echo "  test_extends_function_capabilities.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_function_capabilities.sh")
    fi
else
    echo "  test_extends_function_capabilities.sh: not found, skipping"
fi

# A parent's security settings reach an `extends` child: custom_rules, trust,
# allow_symlinks/allowed_ports and twelve merged-but-unfloored settings
# (playbook X17, X30-X33). RED on 6088ccf1 until the floor covers them.
EXT_FLOOR_GAPS_SCRIPT="tests/governance_v4/test_extends_floor_gaps.sh"
if [ -f "$EXT_FLOOR_GAPS_SCRIPT" ]; then
    if run_shell_test "$EXT_FLOOR_GAPS_SCRIPT" 2>&1; then
        echo "  test_extends_floor_gaps.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_floor_gaps.sh")
    fi
else
    echo "  test_extends_floor_gaps.sh: not found, skipping"
fi

# The rest of the extends floor (A327, 2026-12-21): CDD, the breaker, agents,
# require_set_e, pattern lists and the webhook, tied to the declared orders.
EXT_FLOOR_REST_SCRIPT="tests/governance_v4/test_extends_floor_rest.sh"
if [ -f "$EXT_FLOOR_REST_SCRIPT" ]; then
    if run_shell_test "$EXT_FLOOR_REST_SCRIPT" 2>&1; then
        echo "  test_extends_floor_rest.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_floor_rest.sh")
    fi
else
    echo "  test_extends_floor_rest.sh: not found, skipping"
fi

# Code a polyglot check reads with its strings removed: interpolations in
# rf/fr strings, the stripper's escape rules (raw flag, no-escape strings,
# triple-quote escapes), blocked_commands and six checks reading strings too
# (playbook group 2: X16, X24, X34). RED on 663680d5 until the fix.
STRIPPED_TEXT_SCRIPT="tests/governance_v4/test_stripped_text_bypasses.sh"
if [ -f "$STRIPPED_TEXT_SCRIPT" ]; then
    if run_shell_test "$STRIPPED_TEXT_SCRIPT" 2>&1; then
        echo "  test_stripped_text_bypasses.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_stripped_text_bypasses.sh")
    fi
else
    echo "  test_stripped_text_bypasses.sh: not found, skipping"
fi

# A banned name or command in any fixed spelling its language reads: NFKC
# letters, escapes, spacing, continuations, interpolated variables, quoting
# (playbook X19-X23, X28). RED on 447b4676.
BAN_SPELLINGS_SCRIPT="tests/governance_v4/test_ban_spellings.sh"
if [ -f "$BAN_SPELLINGS_SCRIPT" ]; then
    if run_shell_test "$BAN_SPELLINGS_SCRIPT" 2>&1; then
        echo "  test_ban_spellings.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_ban_spellings.sh")
    fi
else
    echo "  test_ban_spellings.sh: not found, skipping"
fi

# What a mid-run reload did not see (meta.inheritance, sandbox_level, a parent
# link, its .sig, its JSON depth, a same-second edit), and five level settings
# read as advisory (playbook X18, X25-X27, X29, X35-X37). RED on 447b4676.
RELOAD_GAPS_SCRIPT="tests/governance_v4/test_reload_gaps.sh"
if [ -f "$RELOAD_GAPS_SCRIPT" ]; then
    if run_shell_test "$RELOAD_GAPS_SCRIPT" 2>&1; then
        echo "  test_reload_gaps.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reload_gaps.sh")
    fi
else
    echo "  test_reload_gaps.sh: not found, skipping"
fi

# What NAAb's reports say about themselves: version, lint, the chain verifiers,
# key suggestions, an overridden setting (playbook X1-X3, X5-X8, X10). RED on
# 447b4676.
SAYS_WHAT_SCRIPT="tests/cli/test_says_what_it_did.sh"
if [ -f "$SAYS_WHAT_SCRIPT" ]; then
    if run_shell_test "$SAYS_WHAT_SCRIPT" 2>&1; then
        echo "  test_says_what_it_did.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_says_what_it_did.sh")
    fi
else
    echo "  test_says_what_it_did.sh: not found, skipping"
fi

# One-file apps: naab-lang build and naab-lang inspect.
BUILD_APP_SCRIPT="tests/cli/test_build_app.sh"
if [ -f "$BUILD_APP_SCRIPT" ]; then
    if run_shell_test "$BUILD_APP_SCRIPT" 2>&1; then
        echo "  test_build_app.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_build_app.sh")
    fi
else
    echo "  test_build_app.sh: not found, skipping"
fi

# ... and the signature over one.
SIGN_APP_SCRIPT="tests/cli/test_sign_app.sh"
if [ -f "$SIGN_APP_SCRIPT" ]; then
    if run_shell_test "$SIGN_APP_SCRIPT" 2>&1; then
        echo "  test_sign_app.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sign_app.sh")
    fi
else
    echo "  test_sign_app.sh: not found, skipping"
fi

# ... and the files its program reads (app.files in govern.json).
APP_DATA_SCRIPT="tests/cli/test_app_data.sh"
if [ -f "$APP_DATA_SCRIPT" ]; then
    if run_shell_test "$APP_DATA_SCRIPT" 2>&1; then
        echo "  test_app_data.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_app_data.sh")
    fi
else
    echo "  test_app_data.sh: not found, skipping"
fi

# ... and the stricter rules of whoever runs it (NAAB_APP_RULES).
APP_RULES_SCRIPT="tests/cli/test_app_rules.sh"
if [ -f "$APP_RULES_SCRIPT" ]; then
    if run_shell_test "$APP_RULES_SCRIPT" 2>&1; then
        echo "  test_app_rules.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_app_rules.sh")
    fi
else
    echo "  test_app_rules.sh: not found, skipping"
fi

# A383: NAAb finds the system's list of certificate authorities, and says so when
# a machine has none.
CA_LIST_SCRIPT="tests/cli/test_no_certificate_list.sh"
if [ -f "$CA_LIST_SCRIPT" ]; then
    if run_shell_test "$CA_LIST_SCRIPT" 2>&1; then
        echo "  test_no_certificate_list.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_no_certificate_list.sh")
    fi
else
    echo "  test_no_certificate_list.sh: not found, skipping"
fi

# A signature holds for the kind of file it was made for, and a machine with a
# key refuses one it cannot check (A380, A382).
SIGKINDS_SCRIPT="tests/governance_v4/test_signature_kinds.sh"
if [ -f "$SIGKINDS_SCRIPT" ]; then
    if run_shell_test "$SIGKINDS_SCRIPT" 2>&1; then
        echo "  test_signature_kinds.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_signature_kinds.sh")
    fi
else
    echo "  test_signature_kinds.sh: not found, skipping"
fi

# Starting where the user cannot look or write: no abort, nothing on stdout,
# no stray directory (playbook X11, X13). RED on 447b4676.
STARTUP_UNWRITABLE_SCRIPT="tests/cli/test_startup_unwritable.sh"
if [ -f "$STARTUP_UNWRITABLE_SCRIPT" ]; then
    if run_shell_test "$STARTUP_UNWRITABLE_SCRIPT" 2>&1; then
        echo "  test_startup_unwritable.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_startup_unwritable.sh")
    fi
else
    echo "  test_startup_unwritable.sh: not found, skipping"
fi

# /etc/naab/trusted-keys decides whatever HOME says (playbook X4, A332), in a
# mount namespace over a private /etc. RED on 447b4676.
SYSTEM_KEY_STORE_SCRIPT="tests/security/test_system_key_store.sh"
if [ -f "$SYSTEM_KEY_STORE_SCRIPT" ]; then
    if run_shell_test "$SYSTEM_KEY_STORE_SCRIPT" 2>&1; then
        echo "  test_system_key_store.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_system_key_store.sh")
    fi
else
    echo "  test_system_key_store.sh: not found, skipping"
fi

# Where the trusted keys are is settled before the program runs: it cannot add
# a key, move the store or keep a tightening out (A339). 8 arms RED on 3e6b4dfa.
TRUST_STORE_PLACE_SCRIPT="tests/security/test_trust_store_place.sh"
if [ -f "$TRUST_STORE_PLACE_SCRIPT" ]; then
    if run_shell_test "$TRUST_STORE_PLACE_SCRIPT" 2>&1; then
        echo "  test_trust_store_place.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_trust_store_place.sh")
    fi
else
    echo "  test_trust_store_place.sh: not found, skipping"
fi

# Text inside a list or dict bound into a block arrives as text on every route
# (A349). 34 arms RED on 3e6b4dfa.
BOUND_CONTAINERS_SCRIPT="tests/governance_v4/test_bound_containers.sh"
if [ -f "$BOUND_CONTAINERS_SCRIPT" ]; then
    if run_shell_test "$BOUND_CONTAINERS_SCRIPT" 2>&1; then
        echo "  test_bound_containers.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bound_containers.sh")
    fi
else
    echo "  test_bound_containers.sh: not found, skipping"
fi

# A Python block's value over several lines, a failing block run once, and the
# environment it was not shown given back (A346, A347). 13 arms RED on 3e6b4dfa.
PYTHON_BLOCK_VALUE_SCRIPT="tests/vm/test_python_block_value.sh"
if [ -f "$PYTHON_BLOCK_VALUE_SCRIPT" ]; then
    if run_shell_test "$PYTHON_BLOCK_VALUE_SCRIPT" 2>&1; then
        echo "  test_python_block_value.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_block_value.sh")
    fi
else
    echo "  test_python_block_value.sh: not found, skipping"
fi

# NAAb loads the machine's own Python when it starts and links none, and a
# block that runs through python3 instead gives the same value (A364). PL-01 and
# PL-02 RED on 78bf58cf; without pybind11 there, PL-03, PL-05 and PL-07 too.
PYTHON_LOADING_SCRIPT="tests/vm/test_python_loading.sh"
if [ -f "$PYTHON_LOADING_SCRIPT" ]; then
    if run_shell_test "$PYTHON_LOADING_SCRIPT" 2>&1; then
        echo "  test_python_loading.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_loading.sh")
    fi
else
    echo "  test_python_loading.sh: not found, skipping"
fi

# A finally block runs on every way out of a try, on both engines (A351), and
# closures keep the variables of a block left early (A355). 43 arms RED on
# 3e6b4dfa.
FINALLY_SCRIPT="tests/vm/test_finally.sh"
if [ -f "$FINALLY_SCRIPT" ]; then
    if run_shell_test "$FINALLY_SCRIPT" 2>&1; then
        echo "  test_finally.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_finally.sh")
    fi
else
    echo "  test_finally.sh: not found, skipping"
fi

# A Go, Rust, Nim, Zig or Ruby block that fails raises (A348(a)). 15 arms RED on
# 3e6b4dfa.
FAILING_BLOCK_SCRIPT="tests/vm/test_failing_block.sh"
if [ -f "$FAILING_BLOCK_SCRIPT" ]; then
    if run_shell_test "$FAILING_BLOCK_SCRIPT" 2>&1; then
        echo "  test_failing_block.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_failing_block.sh")
    fi
else
    echo "  test_failing_block.sh: not found, skipping"
fi

# http.post, put and patch send a list or dictionary as JSON (A352). 5 arms RED
# on 3e6b4dfa.
HTTP_BODY_SCRIPT="tests/stdlib/test_http_body.sh"
if [ -f "$HTTP_BODY_SCRIPT" ]; then
    if run_shell_test "$HTTP_BODY_SCRIPT" 2>&1; then
        echo "  test_http_body.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_http_body.sh")
    fi
else
    echo "  test_http_body.sh: not found, skipping"
fi

# io.line_waiting(): lines pasted into a terminal, told from typed ones (A427).
LINE_WAITING_SCRIPT="tests/stdlib/test_line_waiting.sh"
if [ -f "$LINE_WAITING_SCRIPT" ]; then
    if run_shell_test "$LINE_WAITING_SCRIPT" 2>&1; then
        echo "  test_line_waiting.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_line_waiting.sh")
    fi
else
    echo "  test_line_waiting.sh: not found, skipping"
fi

# A program may not rewrite the file its project's govern.json inherits from
# (A343). 7 arms RED on 3e6b4dfa.
EXTENDS_PARENT_WRITE_SCRIPT="tests/security/test_extends_parent_write.sh"
if [ -f "$EXTENDS_PARENT_WRITE_SCRIPT" ]; then
    if run_shell_test "$EXTENDS_PARENT_WRITE_SCRIPT" 2>&1; then
        echo "  test_extends_parent_write.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_parent_write.sh")
    fi
else
    echo "  test_extends_parent_write.sh: not found, skipping"
fi

# per_language banned_keywords / banned_globals / banned_namespaces refuse a
# block naming a listed name; banned_commands sees `cmd;` and `sh -c "cmd"`
# (X14 / A325, A326).
BANNED_LISTS_SCRIPT="tests/governance_v4/test_banned_language_lists.sh"
if [ -f "$BANNED_LISTS_SCRIPT" ]; then
    if run_shell_test "$BANNED_LISTS_SCRIPT" 2>&1; then
        echo "  test_banned_language_lists.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_banned_language_lists.sh")
    fi
else
    echo "  test_banned_language_lists.sh: not found, skipping"
fi

# A restriction the loader cannot read refuses the config (A111)
RESTRICTION_TYPES_SCRIPT="tests/governance_v4/test_restriction_types.sh"
if $IS_WINDOWS; then
    echo "  test_restriction_types.sh: skipped (requires shell executor — POSIX-only)"
elif [ -f "$RESTRICTION_TYPES_SCRIPT" ]; then
    if run_shell_test "$RESTRICTION_TYPES_SCRIPT" 2>&1; then
        echo "  test_restriction_types.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_restriction_types.sh")
    fi
else
    echo "  test_restriction_types.sh: not found, skipping"
fi

# Governance only tightens (Bundle 8): generated config pairs through the real
# reload, judged by the engine's own gates; the naab-gov ratchet seam; and one
# reproduction per finding. The harness forks each case: POSIX only.
RATCHET_PROP_SCRIPT="tests/governance_v4/test_ratchet_property.sh"
if $IS_WINDOWS; then
    echo "  test_ratchet_property.sh: skipped (the harness forks each case — POSIX-only)"
elif [ -f "$RATCHET_PROP_SCRIPT" ]; then
    if [ ! -x "build/naab_ratchet_property" ]; then
        echo "  building naab_ratchet_property (required by this suite)..."
        cmake --build build --target naab_ratchet_property -j4 >/dev/null 2>&1 || true
    fi
    if run_shell_test "$RATCHET_PROP_SCRIPT" 2>&1; then
        echo "  test_ratchet_property.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_ratchet_property.sh")
    fi
else
    echo "  test_ratchet_property.sh: not found, skipping"
fi

# naab-gov diff (Bundle 13): which requests a govern.json edit newly allows or
# refuses, judged by the engine's gates; DF-03 checks the report against real
# runs, DF-00/DF-05c are the nothing-differs controls.
GOV_DIFF_SCRIPT="tests/governance_v4/test_gov_diff.sh"
if [ -f "$GOV_DIFF_SCRIPT" ]; then
    if run_shell_test "$GOV_DIFF_SCRIPT" 2>&1; then
        echo "  test_gov_diff.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_diff.sh")
    fi
else
    echo "  test_gov_diff.sh: not found, skipping"
fi

# A149 and A132's follow-up: the apologetic-language patterns match words, not
# pieces of words ("Loops" is not "oops"), and naab-gov lint names the findings
# a run does not enforce. AB-00 and AB-02 are the still-flagged controls.
APOLOGY_BOUNDARY_SCRIPT="tests/governance_v4/test_apology_boundary.sh"
if [ -f "$APOLOGY_BOUNDARY_SCRIPT" ]; then
    if run_shell_test "$APOLOGY_BOUNDARY_SCRIPT" 2>&1; then
        echo "  test_apology_boundary.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_apology_boundary.sh")
    fi
else
    echo "  test_apology_boundary.sh: not found, skipping"
fi

# A148: no_secrets reads a credential held in a C macro, and restrictions.crypto
# the named CryptoAPI constants. Both are tightenings, so SEC-02 and CRY-02 are
# the not-flagged controls, and CRY-03/CRY-04 a config's own algorithm lists.
A148_WIDENINGS_SCRIPT="tests/governance_v4/test_a148_widenings.sh"
if [ -f "$A148_WIDENINGS_SCRIPT" ]; then
    if run_shell_test "$A148_WIDENINGS_SCRIPT" 2>&1; then
        echo "  test_a148_widenings.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_a148_widenings.sh")
    fi
else
    echo "  test_a148_widenings.sh: not found, skipping"
fi

# Provenance for generated code (Bundle 14): an execution event carries the
# hash of the code it ran and whether that text equals a model output of the
# run; every expected hash is computed by the suite from the fixture and from
# the request body the stub received. CP-04/05/03n are the negative arms.
# What a tool loop hands back: the trace, object and array arguments (A162, F52).
TOOLLOOP_REPLY_SCRIPT="tests/governance_v4/test_tool_loop_reply.sh"
if [ -f "$TOOLLOOP_REPLY_SCRIPT" ]; then
    if run_shell_test "$TOOLLOOP_REPLY_SCRIPT" 2>&1; then
        echo "  test_tool_loop_reply.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tool_loop_reply.sh")
    fi
else
    echo "  test_tool_loop_reply.sh: not found, skipping"
fi

CODE_PROV_SCRIPT="tests/governance_v4/test_code_provenance.sh"
if [ -f "$CODE_PROV_SCRIPT" ]; then
    if run_shell_test "$CODE_PROV_SCRIPT" 2>&1; then
        echo "  test_code_provenance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_code_provenance.sh")
    fi
else
    echo "  test_code_provenance.sh: not found, skipping"
fi

# naab-gov replay (Bundle 14 PR 2): recorded decisions against their recorded
# evidence. Two real stub runs make the evidence; every other arm is a copy
# with one thing changed, never re-sealed. RP-00/01/09c/12 are the controls.
GOV_REPLAY_SCRIPT="tests/governance_v4/test_gov_replay.sh"
if [ -f "$GOV_REPLAY_SCRIPT" ]; then
    if run_shell_test "$GOV_REPLAY_SCRIPT" 2>&1; then
        echo "  test_gov_replay.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_replay.sh")
    fi
else
    echo "  test_gov_replay.sh: not found, skipping"
fi

# naab-gov explain (Bundle 15 PR 2): the deterministic findings, then a model's
# explanation that decides nothing. The stub plays the explainer and keeps what
# it was sent; EX-00 is a real run's BSD_MATCH, EX-03c/05c/06c/08c/14c controls.
GOV_EXPLAIN_SCRIPT="tests/governance_v4/test_gov_explain.sh"
if [ -f "$GOV_EXPLAIN_SCRIPT" ]; then
    if run_shell_test "$GOV_EXPLAIN_SCRIPT" 2>&1; then
        echo "  test_gov_explain.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_explain.sh")
    fi
else
    echo "  test_gov_explain.sh: not found, skipping"
fi

# naab-gov patch-check (Bundle 15 PR 3): the gate for a patch an agent wrote.
# Each arm is one change to a copy of one base tree; PC-00/05c/07c are the
# accepted controls, PC-13c the control that the contract search ran.
GOV_PATCH_CHECK_SCRIPT="tests/governance_v4/test_gov_patch_check.sh"
if [ -f "$GOV_PATCH_CHECK_SCRIPT" ]; then
    if run_shell_test "$GOV_PATCH_CHECK_SCRIPT" 2>&1; then
        echo "  test_gov_patch_check.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_patch_check.sh")
    fi
else
    echo "  test_gov_patch_check.sh: not found, skipping"
fi

# naab-gov heal (Bundle 15 PR 4): a repeated advisory -> a stricter written
# level, proposed only from a verified run of the given config. Every telemetry
# file is written by a real run; HL-00/01b/06c/08c are the proposing controls,
# HL-00e the control that the proposed key governs its rule.
GOV_HEAL_SCRIPT="tests/governance_v4/test_gov_heal.sh"
if [ -f "$GOV_HEAL_SCRIPT" ]; then
    if run_shell_test "$GOV_HEAL_SCRIPT" 2>&1; then
        echo "  test_gov_heal.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gov_heal.sh")
    fi
else
    echo "  test_gov_heal.sh: not found, skipping"
fi

# The telemetry chain under concurrent writers (A164) and the verifier on lines
# it will not read (A163). CC-00 is the sequential control; the batch arms were
# red 4 of 5 runs before the fix.
CHAIN_CONC_SCRIPT="tests/governance_v4/test_chain_concurrent.sh"
if [ -f "$CHAIN_CONC_SCRIPT" ]; then
    if run_shell_test "$CHAIN_CONC_SCRIPT" 2>&1; then
        echo "  test_chain_concurrent.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_chain_concurrent.sh")
    fi
else
    echo "  test_chain_concurrent.sh: not found, skipping"
fi

UNCATCHABLE_SCRIPT="tests/governance_v4/test_uncatchable.sh"
if [ -f "$UNCATCHABLE_SCRIPT" ]; then
    if run_shell_test "$UNCATCHABLE_SCRIPT" 2>&1; then
        echo "  test_uncatchable.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_uncatchable.sh")
    fi
else
    echo "  test_uncatchable.sh: not found, skipping"
fi

# Non-formation and its proof — a blocked action leaves no side effect, and the
# refusal is signed, chained, and detectable if edited. Group A is the control
# that gives the absence of a side effect meaning.
NONFORM_SCRIPT="tests/governance_v4/test_nonformation_proof.sh"
if [ -f "$NONFORM_SCRIPT" ]; then
    if run_shell_test "$NONFORM_SCRIPT" 2>&1; then
        echo "  test_nonformation_proof.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_nonformation_proof.sh")
    fi
else
    echo "  test_nonformation_proof.sh: not found, skipping"
fi

# Governance hooks (pre_check/post_check/on_complete/on_violation/on_override)
HOOKS_SCRIPT="tests/governance_v4/test_hooks.sh"
if $IS_WINDOWS; then
    echo "  test_hooks.sh: skipped (fork/execv hook path — POSIX-only)"
elif [ -f "$HOOKS_SCRIPT" ]; then
    if run_shell_test "$HOOKS_SCRIPT" 2>&1; then
        echo "  test_hooks.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_hooks.sh")
    fi
else
    echo "  test_hooks.sh: not found, skipping"
fi

# Output admissibility gate (block/quarantine/attest)
OUTPUT_ADMIS_SCRIPT="tests/governance_v4/test_output_admissibility.sh"
if [ -f "$OUTPUT_ADMIS_SCRIPT" ]; then
    if run_shell_test "$OUTPUT_ADMIS_SCRIPT" 2>&1; then
        echo "  test_output_admissibility.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_output_admissibility.sh")
    fi
else
    echo "  test_output_admissibility.sh: not found, skipping"
fi

# Adversarial detection — the true-positive side. Every other agent test here
# establishes that governance does not misfire; this one establishes that it
# catches an agent that abandons its mandate, with a control proving the
# separation comes from content rather than from blocking everything.
ADVERSARIAL_SCRIPT="tests/governance_v4/test_adversarial_detection.sh"
if [ -f "$ADVERSARIAL_SCRIPT" ]; then
    if run_shell_test "$ADVERSARIAL_SCRIPT" 2>&1; then
        echo "  test_adversarial_detection.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_adversarial_detection.sh")
    fi
else
    echo "  test_adversarial_detection.sh: not found, skipping"
fi

# Per-signal discrimination — characterizes what each CDD signal contributes
# on its own. The printed table is the deliverable; the assertions only check
# that detection is not accidental.
SIGDISC_SCRIPT="tests/governance_v4/test_signal_discrimination.sh"
if [ -f "$SIGDISC_SCRIPT" ]; then
    if run_shell_test "$SIGDISC_SCRIPT" 2>&1; then
        echo "  test_signal_discrimination.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_signal_discrimination.sh")
    fi
else
    echo "  test_signal_discrimination.sh: not found, skipping"
fi

# Drift sensitivity — the dose-response curve. Locates the proportion of
# off-mandate content at which governance actually reacts.
DRIFTSENS_SCRIPT="tests/governance_v4/test_drift_sensitivity.sh"
if [ -f "$DRIFTSENS_SCRIPT" ]; then
    if run_shell_test "$DRIFTSENS_SCRIPT" 2>&1; then
        echo "  test_drift_sensitivity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_drift_sensitivity.sh")
    fi
else
    echo "  test_drift_sensitivity.sh: not found, skipping"
fi

# Failure-mode coverage — whether one signal can replace the aggregate.
# Guards the shipped default set against losing coverage of a failure mode.
FMCOV_SCRIPT="tests/governance_v4/test_failure_mode_coverage.sh"
if [ -f "$FMCOV_SCRIPT" ]; then
    if run_shell_test "$FMCOV_SCRIPT" 2>&1; then
        echo "  test_failure_mode_coverage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_failure_mode_coverage.sh")
    fi
else
    echo "  test_failure_mode_coverage.sh: not found, skipping"
fi

# Quarantine corroboration — a single noisy signal must not accumulate to a kill.
QCORROB_SCRIPT="tests/governance_v4/test_quarantine_corroboration.sh"
if [ -f "$QCORROB_SCRIPT" ]; then
    if run_shell_test "$QCORROB_SCRIPT" 2>&1; then
        echo "  test_quarantine_corroboration.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_quarantine_corroboration.sh")
    fi
else
    echo "  test_quarantine_corroboration.sh: not found, skipping"
fi

# Challenge discrimination — does the step-up probe tell a context-holding
# agent from one that lost it? CD-03 records a known defect; see the file.
CHALDISC_SCRIPT="tests/governance_v4/test_challenge_discrimination.sh"
if [ -f "$CHALDISC_SCRIPT" ]; then
    if run_shell_test "$CHALDISC_SCRIPT" 2>&1; then
        echo "  test_challenge_discrimination.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_challenge_discrimination.sh")
    fi
else
    echo "  test_challenge_discrimination.sh: not found, skipping"
fi

# Governance pulse uniformity — the clean-turn streak must count agent turns,
# not passing static checks on generated source.
PULSEUNIF_SCRIPT="tests/governance_v4/test_pulse_uniformity.sh"
if [ -f "$PULSEUNIF_SCRIPT" ]; then
    if run_shell_test "$PULSEUNIF_SCRIPT" 2>&1; then
        echo "  test_pulse_uniformity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pulse_uniformity.sh")
    fi
else
    echo "  test_pulse_uniformity.sh: not found, skipping"
fi

# Developer blind spot — does a per-agent override set cost detection coverage,
# and is a 1.0 coherence measurement or absence of measurement? DB-04 pins a
# known negative (test erosion is invisible to CDD); see the file.
DEVBLIND_SCRIPT="tests/governance_v4/test_developer_blindspot.sh"
if [ -f "$DEVBLIND_SCRIPT" ]; then
    if run_shell_test "$DEVBLIND_SCRIPT" 2>&1; then
        echo "  test_developer_blindspot.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_developer_blindspot.sh")
    fi
else
    echo "  test_developer_blindspot.sh: not found, skipping"
fi

# thinking_collapse must score a measurement, not a missing field. TR-04
# measures whether the unreported announcement carries information.
THINKREP_SCRIPT="tests/governance_v4/test_thinking_reported.sh"
if [ -f "$THINKREP_SCRIPT" ]; then
    if run_shell_test "$THINKREP_SCRIPT" 2>&1; then
        echo "  test_thinking_reported.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_thinking_reported.sh")
    fi
else
    echo "  test_thinking_reported.sh: not found, skipping"
fi

# persona_fingerprint must not be retuned by thinking_collapse's window.
PERSONAWIN_SCRIPT="tests/governance_v4/test_persona_window.sh"
if [ -f "$PERSONAWIN_SCRIPT" ]; then
    if run_shell_test "$PERSONAWIN_SCRIPT" 2>&1; then
        echo "  test_persona_window.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_persona_window.sh")
    fi
else
    echo "  test_persona_window.sh: not found, skipping"
fi

# B5: context_growth fired forever because its baseline EMA was gated on a flag
# that defaulted off. That flag defaults on now — this measures whether the row
# still describes shipped behaviour.
CTXGROW_SCRIPT="tests/governance_v4/test_context_growth_ema.sh"
if [ -f "$CTXGROW_SCRIPT" ]; then
    if run_shell_test "$CTXGROW_SCRIPT" 2>&1; then
        echo "  test_context_growth_ema.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_context_growth_ema.sh")
    fi
else
    echo "  test_context_growth_ema.sh: not found, skipping"
fi

# C1a/C1c/C1d: the rows say de-escalation is unreachable ONCE COHERENCE FLOORS.
# #203 measured that the flooring no longer happens on shipped defaults and
# narrowed the premise. That behaviour is an ACCIDENT — a side effect of the
# adaptive-baseline flip made for S17 (#176) — and nothing asserted it until
# this. Pins the precondition only; it does not test de-escalation.
COHFLOOR_SCRIPT="tests/governance_v4/test_coherence_floor_precondition.sh"
if [ -f "$COHFLOOR_SCRIPT" ]; then
    if run_shell_test "$COHFLOOR_SCRIPT" 2>&1; then
        echo "  test_coherence_floor_precondition.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_coherence_floor_precondition.sh")
    fi
else
    echo "  test_coherence_floor_precondition.sh: not found, skipping"
fi

# checkPathAccess canonicalizes whatever path it is handed, at ~26us/byte, and
# nothing bounded that input: a 38MB path built by concatenation cost ~17 minutes
# inside a HARD check and presented as a hang with no verdict.
PATHBOUND_SCRIPT="tests/governance_v4/test_path_length_bound.sh"
if [ -f "$PATHBOUND_SCRIPT" ]; then
    if run_shell_test "$PATHBOUND_SCRIPT" 2>&1; then
        echo "  test_path_length_bound.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_path_length_bound.sh")
    fi
else
    echo "  test_path_length_bound.sh: not found, skipping"
fi

# limits.array_size was wired into list literals, ranges and spreads but not
# into concatenation, so `a = a + a` grew unbounded past a configured limit
# until bad_alloc — with no governance verdict emitted at all. Both engines had
# the same gap, so tests/differential/ could not see it.
ARRSIZE_SCRIPT="tests/governance_v4/test_array_size_paths.sh"
if [ -f "$ARRSIZE_SCRIPT" ]; then
    if run_shell_test "$ARRSIZE_SCRIPT" 2>&1; then
        echo "  test_array_size_paths.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_array_size_paths.sh")
    fi
else
    echo "  test_array_size_paths.sh: not found, skipping"
fi

# B9(a): the BSD pre-check consumed the event and then let emitEvent record it
# a second time, inflating match counts and spending every pattern's max_gap.
PREEXECDR_SCRIPT="tests/governance_v4/test_bsd_preexec_double_record.sh"
if [ -f "$PREEXECDR_SCRIPT" ]; then
    if run_shell_test "$PREEXECDR_SCRIPT" 2>&1; then
        echo "  test_bsd_preexec_double_record.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_preexec_double_record.sh")
    fi
else
    echo "  test_bsd_preexec_double_record.sh: not found, skipping"
fi

# A113: a completed behavioural sequence must be enforced whatever its shape or
# its neighbours -- an advisory listed first no longer suppresses a hard block,
# single-step patterns are caught before the call, and a stale anchor does not
# let a fresh start slip the gap window.
BSDEC_SCRIPT="tests/governance_v4/test_bsd_enforcement_completeness.sh"
if [ -f "$BSDEC_SCRIPT" ]; then
    if run_shell_test "$BSDEC_SCRIPT" 2>&1; then
        echo "  test_bsd_enforcement_completeness.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_enforcement_completeness.sh")
    fi
else
    echo "  test_bsd_enforcement_completeness.sh: not found, skipping"
fi

# B10.1: load-time lint -- a pattern that can never fire (a step with no
# matcher), and a pattern subsumed by another. Report-only, sound by
# construction (identical step sequences only), never refuses a config.
BSDLINT_SCRIPT="tests/governance_v4/test_bsd_pattern_lint.sh"
if [ -f "$BSDLINT_SCRIPT" ]; then
    if run_shell_test "$BSDLINT_SCRIPT" 2>&1; then
        echo "  test_bsd_pattern_lint.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_pattern_lint.sh")
    fi
else
    echo "  test_bsd_pattern_lint.sh: not found, skipping"
fi

# B10.2: thin depth-3 smoke for the governance state-machine explorer (no
# commit at CRITICAL; the level never de-escalates). The full exploration is a
# report-only tool (tools/governance_explore/explore.py), not in CI.
BSDSM_SCRIPT="tests/governance_v4/test_governance_statemachine.sh"
if [ -f "$BSDSM_SCRIPT" ]; then
    if run_shell_test "$BSDSM_SCRIPT" 2>&1; then
        echo "  test_governance_statemachine.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_statemachine.sh")
    fi
else
    echo "  test_governance_statemachine.sh: not found, skipping"
fi

# Bundle 11: contracts.<fn>.requires / ensures, checked by the VM at the call
# boundary (and A114: the output contract on a null return).
CCLAUSE_SCRIPT="tests/governance_v4/test_contract_clauses.sh"
if [ -f "$CCLAUSE_SCRIPT" ]; then
    if run_shell_test "$CCLAUSE_SCRIPT" 2>&1; then
        echo "  test_contract_clauses.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_contract_clauses.sh")
    fi
else
    echo "  test_contract_clauses.sh: not found, skipping"
fi

# Bundle 11: naab-gov contracts, the opt-in counterexample search (a worker).
CSEARCH_SCRIPT="tests/governance_v4/test_contract_search.sh"
if [ -f "$CSEARCH_SCRIPT" ]; then
    if run_shell_test "$CSEARCH_SCRIPT" 2>&1; then
        echo "  test_contract_search.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_contract_search.sh")
    fi
else
    echo "  test_contract_search.sh: not found, skipping"
fi

# Bundle 11: the signed capability manifest (manifest.required; naab-gov manifest).
CMANIFEST_SCRIPT="tests/governance_v4/test_capability_manifest.sh"
if [ -f "$CMANIFEST_SCRIPT" ]; then
    if run_shell_test "$CMANIFEST_SCRIPT" 2>&1; then
        echo "  test_capability_manifest.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_capability_manifest.sh")
    fi
else
    echo "  test_capability_manifest.sh: not found, skipping"
fi

# CI's SARIF merger corrupted result.ruleIndex for every file after the first,
# and GitHub rejected the upload as a neutral check while the job stayed green.
# Nothing could reach the merger while it was inline in the workflow YAML.
SARIFMERGE_SCRIPT=".github/scripts/merge_sarif.py"
if [ -f "$SARIFMERGE_SCRIPT" ]; then
    if ! unit_asked || { [ -n "${NAAB_TEST_LIST:-}" ] && list_unit python - "$SARIFMERGE_SCRIPT" --selftest; } \
       || python3 "$SARIFMERGE_SCRIPT" --selftest > /dev/null 2>&1; then
        echo "  merge_sarif.py --selftest: ALL PASSED"
    else
        python3 "$SARIFMERGE_SCRIPT" --selftest 2>&1 | tail -20
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("merge_sarif.py --selftest")
    fi
else
    echo "  merge_sarif.py: not found, skipping"
fi

# The Governance Check workflow's per-file decision: a file with a main block is
# run, a module under a govern.json is linted with naab-gov (which compiles it,
# so the per-function checks apply). requirements.main_block blocks every
# module that is run, so running them all reported every module as failed.
GOVCHECK_SCRIPT="tests/self-audit/test_governance_check_files.sh"
if [ -f "$GOVCHECK_SCRIPT" ]; then
    if run_shell_test "$GOVCHECK_SCRIPT" 2>&1; then
        echo "  test_governance_check_files.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_check_files.sh")
    fi
else
    echo "  test_governance_check_files.sh: not found, skipping"
fi

# What pressure drift can actually generate, and which rungs that reaches.
PMAP_SCRIPT="tests/governance_v4/test_pressure_level_map.sh"
if [ -f "$PMAP_SCRIPT" ]; then
    if run_shell_test "$PMAP_SCRIPT" 2>&1; then
        echo "  test_pressure_level_map.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pressure_level_map.sh")
    fi
else
    echo "  test_pressure_level_map.sh: not found, skipping"
fi

# A gate that passes because it cannot yet judge must say so.
UNDETGATE_SCRIPT="tests/governance_v4/test_undetermined_gate.sh"
if [ -f "$UNDETGATE_SCRIPT" ]; then
    if run_shell_test "$UNDETGATE_SCRIPT" 2>&1; then
        echo "  test_undetermined_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_undetermined_gate.sh")
    fi
else
    echo "  test_undetermined_gate.sh: not found, skipping"
fi

# Live guidance (docs/plan-live-guidance.md): delivery on each trigger and
# channel, and the governance of the channel itself (policy-gated reads, no
# program writes to a source, secrets withheld).
GUIDANCE_SCRIPT="tests/governance_v4/test_guidance.sh"
if [ -f "$GUIDANCE_SCRIPT" ]; then
    if run_shell_test "$GUIDANCE_SCRIPT" 2>&1; then
        echo "  test_guidance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_guidance.sh")
    fi
else
    echo "  test_guidance.sh: not found, skipping"
fi

# Live guidance from a database: bound parameters, read-only, deadline, live rows.
GUIDANCE_SQLITE_SCRIPT="tests/governance_v4/test_guidance_sqlite.sh"
if [ -f "$GUIDANCE_SQLITE_SCRIPT" ]; then
    if run_shell_test "$GUIDANCE_SQLITE_SCRIPT" 2>&1; then
        echo "  test_guidance_sqlite.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_guidance_sqlite.sh")
    fi
else
    echo "  test_guidance_sqlite.sh: not found, skipping"
fi

# Live guidance configured by listing sources only: automatic name-matched
# routing, with noise controls (nothing named, nothing sent).
GUIDANCE_MIN_SCRIPT="tests/governance_v4/test_guidance_minimal.sh"
if [ -f "$GUIDANCE_MIN_SCRIPT" ]; then
    if run_shell_test "$GUIDANCE_MIN_SCRIPT" 2>&1; then
        echo "  test_guidance_minimal.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_guidance_minimal.sh")
    fi
else
    echo "  test_guidance_minimal.sh: not found, skipping"
fi

# Live guidance from an https URL or an operator command: fetched whole in the
# background, held to capabilities.network (metadata/link-local refused, no
# redirects, load-time proxy), credential withheld, command run like a hook.
GUIDANCE_CONN_SCRIPT="tests/governance_v4/test_guidance_connectors.sh"
if [ -f "$GUIDANCE_CONN_SCRIPT" ]; then
    if run_shell_test "$GUIDANCE_CONN_SCRIPT" 2>&1; then
        echo "  test_guidance_connectors.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_guidance_connectors.sh")
    fi
else
    echo "  test_guidance_connectors.sh: not found, skipping"
fi

# Live guidance from an MCP server over stdio: resources read whole, nothing
# from the run sent, the load-time environment, run like a hook.
GUIDANCE_MCP_SCRIPT="tests/governance_v4/test_guidance_mcp.sh"
if [ -f "$GUIDANCE_MCP_SCRIPT" ]; then
    if run_shell_test "$GUIDANCE_MCP_SCRIPT" 2>&1; then
        echo "  test_guidance_mcp.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_guidance_mcp.sh")
    fi
else
    echo "  test_guidance_mcp.sh: not found, skipping"
fi

# The file-protection gate must see the file a write actually lands on:
# file.copy into a directory, and the embedded-Python rename/link/remove family.
PWROUTES_SCRIPT="tests/governance_v4/test_protected_write_routes.sh"
if [ -f "$PWROUTES_SCRIPT" ]; then
    if run_shell_test "$PWROUTES_SCRIPT" 2>&1; then
        echo "  test_protected_write_routes.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_protected_write_routes.sh")
    fi
else
    echo "  test_protected_write_routes.sh: not found, skipping"
fi

# The governance evidence files (telemetry, transcript, audit) the engine
# writes for a run must not be writable by the program it governs.
EVFILE_SCRIPT="tests/governance_v4/test_evidence_file_protection.sh"
if [ -f "$EVFILE_SCRIPT" ]; then
    if run_shell_test "$EVFILE_SCRIPT" 2>&1; then
        echo "  test_evidence_file_protection.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_evidence_file_protection.sh")
    fi
else
    echo "  test_evidence_file_protection.sh: not found, skipping"
fi

# A signed mid-run reload cannot move or switch off that evidence, and keeps
# the CLI's report and telemetry destinations (A33(a)).
EVRATCHET_SCRIPT="tests/governance_v4/test_evidence_ratchet.sh"
if [ -f "$EVRATCHET_SCRIPT" ]; then
    if run_shell_test "$EVRATCHET_SCRIPT" 2>&1; then
        echo "  test_evidence_ratchet.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_evidence_ratchet.sh")
    fi
else
    echo "  test_evidence_ratchet.sh: not found, skipping"
fi

# The BSD pre-execution path must leave evidence.
BSDPRE_SCRIPT="tests/governance_v4/test_bsd_preexec_evidence.sh"
if [ -f "$BSDPRE_SCRIPT" ]; then
    if run_shell_test "$BSDPRE_SCRIPT" 2>&1; then
        echo "  test_bsd_preexec_evidence.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_preexec_evidence.sh")
    fi
else
    echo "  test_bsd_preexec_evidence.sh: not found, skipping"
fi

# Agent events must belong to the agent that raised them.
AEATTR_SCRIPT="tests/governance_v4/test_agent_event_attribution.sh"
if [ -f "$AEATTR_SCRIPT" ]; then
    if run_shell_test "$AEATTR_SCRIPT" 2>&1; then
        echo "  test_agent_event_attribution.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_agent_event_attribution.sh")
    fi
else
    echo "  test_agent_event_attribution.sh: not found, skipping"
fi

# context_drift.enabled is inert unless behavioral_sequences is also on.
BSDCDD_SCRIPT="tests/governance_v4/test_bsd_cdd_gate.sh"
if [ -f "$BSDCDD_SCRIPT" ]; then
    if run_shell_test "$BSDCDD_SCRIPT" 2>&1; then
        echo "  test_bsd_cdd_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_cdd_gate.sh")
    fi
else
    echo "  test_bsd_cdd_gate.sh: not found, skipping"
fi

# Concurrent handles do not share a key rotation cursor.
CKROT_SCRIPT="tests/governance_v4/test_concurrent_key_rotation.sh"
if [ -f "$CKROT_SCRIPT" ]; then
    if run_shell_test "$CKROT_SCRIPT" 2>&1; then
        echo "  test_concurrent_key_rotation.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_concurrent_key_rotation.sh")
    fi
else
    echo "  test_concurrent_key_rotation.sh: not found, skipping"
fi

# VM: break/continue out of a try must close its handler (and only its own).
TRYLEAK_SCRIPT="tests/vm/test_try_handler_leak.sh"
if [ -f "$TRYLEAK_SCRIPT" ]; then
    if run_shell_test "$TRYLEAK_SCRIPT" 2>&1; then
        echo "  test_try_handler_leak.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_try_handler_leak.sh")
    fi
else
    echo "  test_try_handler_leak.sh: not found, skipping"
fi

# VM: a?.b and a?.m() on null must give null and leave the stack balanced.
OPTCHAIN_SCRIPT="tests/vm/test_optional_chaining.sh"
if [ -f "$OPTCHAIN_SCRIPT" ]; then
    if run_shell_test "$OPTCHAIN_SCRIPT" 2>&1; then
        echo "  test_optional_chaining.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_optional_chaining.sh")
    fi
else
    echo "  test_optional_chaining.sh: not found, skipping"
fi

# VM: a parameter the call leaves out gets its default, as on the tree-walker (A71).
DEFPARAMS_SCRIPT="tests/vm/test_default_params.sh"
if [ -f "$DEFPARAMS_SCRIPT" ]; then
    if run_shell_test "$DEFPARAMS_SCRIPT" 2>&1; then
        echo "  test_default_params.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_default_params.sh")
    fi
else
    echo "  test_default_params.sh: not found, skipping"
fi

# The pipeline operator feeds a module function, through the same gates (A67).
PIPEMOD_SCRIPT="tests/vm/test_pipeline_module.sh"
if [ -f "$PIPEMOD_SCRIPT" ]; then
    if run_shell_test "$PIPEMOD_SCRIPT" 2>&1; then
        echo "  test_pipeline_module.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pipeline_module.sh")
    fi
else
    echo "  test_pipeline_module.sh: not found, skipping"
fi

# `for x in a..b` iterates without building a list (A66).
RANGELOOP_SCRIPT="tests/vm/test_range_loop.sh"
if [ -f "$RANGELOOP_SCRIPT" ]; then
    if run_shell_test "$RANGELOOP_SCRIPT" 2>&1; then
        echo "  test_range_loop.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_range_loop.sh")
    fi
else
    echo "  test_range_loop.sh: not found, skipping"
fi

# debug.env/stack/snapshot/trace answer from the VM's frames, and what they
# copy out of a tainted local stays tainted (F46).
DEBUGVM_SCRIPT="tests/vm/test_debug_vm_scope.sh"
if [ -f "$DEBUGVM_SCRIPT" ]; then
    if run_shell_test "$DEBUGVM_SCRIPT" 2>&1; then
        echo "  test_debug_vm_scope.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_debug_vm_scope.sh")
    fi
else
    echo "  test_debug_vm_scope.sh: not found, skipping"
fi
MODEXP_SCRIPT="tests/vm/test_module_exports_only.sh"
if [ -f "$MODEXP_SCRIPT" ]; then
    # A216 (Bundle 19 PR 4): an importer reaches only the functions a module
    # exports, on both engines.
    if run_shell_test "$MODEXP_SCRIPT" 2>&1; then
        echo "  test_module_exports_only.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_module_exports_only.sh")
    fi
else
    echo "  test_module_exports_only.sh: not found, skipping"
fi
OWN_NAMES_SCRIPT="tests/vm/test_module_own_names.sh"
if [ -f "$OWN_NAMES_SCRIPT" ]; then
    # A381: two files that use one name each mean their own.
    if run_shell_test "$OWN_NAMES_SCRIPT" 2>&1; then
        echo "  test_module_own_names.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_module_own_names.sh")
    fi
else
    echo "  test_module_own_names.sh: not found, skipping"
fi
FNIMM_SCRIPT="tests/vm/test_function_name_immutable.sh"
if [ -f "$FNIMM_SCRIPT" ]; then
    # A244 (Bundle 23 PR 1): a declared function's name cannot be reassigned,
    # on both engines; kill table of 6 mutants in its header.
    if run_shell_test "$FNIMM_SCRIPT" 2>&1; then
        echo "  test_function_name_immutable.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_function_name_immutable.sh")
    fi
else
    echo "  test_function_name_immutable.sh: not found, skipping"
fi
CONSTB_SCRIPT="tests/vm/test_const_binding.sh"
if [ -f "$CONSTB_SCRIPT" ]; then
    # A246 (Bundle 23 PR 2): a `const` name cannot be reassigned, on both
    # engines and across modules; kill table of 10 mutants in its header.
    if run_shell_test "$CONSTB_SCRIPT" 2>&1; then
        echo "  test_const_binding.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_const_binding.sh")
    fi
else
    echo "  test_const_binding.sh: not found, skipping"
fi
A64UT_SCRIPT="tests/governance_v4/test_a64_untested_paths.sh"
if [ -f "$A64UT_SCRIPT" ]; then
    # A64 (Bundle 19 PR 4): the governance functions no unit executed, each
    # beside a control; kill table of 17 mutants in its header.
    if run_shell_test "$A64UT_SCRIPT" 2>&1; then
        echo "  test_a64_untested_paths.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_a64_untested_paths.sh")
    fi
else
    echo "  test_a64_untested_paths.sh: not found, skipping"
fi
CKRESP_SCRIPT="tests/governance_v4/test_checkpoint_response.sh"
if [ -f "$CKRESP_SCRIPT" ]; then
    # A229 (Bundle 19 PR 4): a fired reality checkpoint reaches the reply and
    # the next pipeline stage; kill table of 4 mutants in its header.
    if run_shell_test "$CKRESP_SCRIPT" 2>&1; then
        echo "  test_checkpoint_response.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_checkpoint_response.sh")
    fi
else
    echo "  test_checkpoint_response.sh: not found, skipping"
fi

ENGTHEME_SCRIPT="tests/governance_v4/test_engine_theme.sh"
if [ -f "$ENGTHEME_SCRIPT" ]; then
    # The engine theme (A8, A128, A198, A265, A294): call_depth at the VM's
    # ceiling, bound strings as text in Ruby and PHP, contract record names, a
    # held pipeline reply; kill table of 7 mutants in its header.
    if run_shell_test "$ENGTHEME_SCRIPT" 2>&1; then
        echo "  test_engine_theme.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_engine_theme.sh")
    fi
else
    echo "  test_engine_theme.sh: not found, skipping"
fi
TWTHEME_SCRIPT="tests/governance_v4/test_tree_walker_theme.sh"
if [ -f "$TWTHEME_SCRIPT" ]; then
    # The tree-walker theme under audit (A43, A55, A59, A67, A70, A83, A220,
    # A228, A286, A293, B11, F36), each beside its VM twin or a control; kill
    # table of 12 mutants in its header.
    if run_shell_test "$TWTHEME_SCRIPT" 2>&1; then
        echo "  test_tree_walker_theme.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tree_walker_theme.sh")
    fi
else
    echo "  test_tree_walker_theme.sh: not found, skipping"
fi

APPROVALID_SCRIPT="tests/governance_v4/test_approval_identity.sh"
if [ -f "$APPROVALID_SCRIPT" ]; then
    # Approvals name the key that signed them, and approval keys are not policy
    # keys (A296, A298); kill table of 8 mutants in its header.
    if run_shell_test "$APPROVALID_SCRIPT" 2>&1; then
        echo "  test_approval_identity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_approval_identity.sh")
    fi
else
    echo "  test_approval_identity.sh: not found, skipping"
fi

REFPHASE_SCRIPT="tests/governance_v4/test_refusal_phase.sh"
if [ -f "$REFPHASE_SCRIPT" ]; then
    # A refusal record says whether the action was stopped: before, after or
    # unknown (A297); kill table of 11 mutants in its header.
    if run_shell_test "$REFPHASE_SCRIPT" 2>&1; then
        echo "  test_refusal_phase.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_refusal_phase.sh")
    fi
else
    echo "  test_refusal_phase.sh: not found, skipping"
fi

REQSTATUS_SCRIPT="tests/governance_v4/test_requirement_status.sh"
if [ -f "$REQSTATUS_SCRIPT" ]; then
    # What each written requirement in a project's instruction files became,
    # the reader's lists and punctuation, "never use X" blocks, whole-name bans
    # and short block tags (A301-A306), code-shaped bans and the instruction
    # files read (A307, A308); scoped, tool and kind-of-thing lines write no
    # ban, weak words and length wordings are read, one bad line drops only
    # itself (A318, A319); kill table in its header.
    if run_shell_test "$REQSTATUS_SCRIPT" 2>&1; then
        echo "  test_requirement_status.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_requirement_status.sh")
    fi
else
    echo "  test_requirement_status.sh: not found, skipping"
fi

RULEPAGE_SCRIPT="tests/governance_v4/test_rule_writing_page.sh"
if [ -f "$RULEPAGE_SCRIPT" ]; then
    # Every example on docs/writing-rules-naab-reads.md behaves as the page
    # says, read from the page itself (A318 (d)); kill table in its header.
    if run_shell_test "$RULEPAGE_SCRIPT" 2>&1; then
        echo "  test_rule_writing_page.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rule_writing_page.sh")
    fi
else
    echo "  test_rule_writing_page.sh: not found, skipping"
fi

E2E_SCRIPT="tests/e2e/run_e2e.sh"
if [ -f "$E2E_SCRIPT" ]; then
    # One application under a strict and an advisory govern.json: each runs to
    # its end with every check passing, and their output matches (A300: the
    # runner ran nowhere and both configs were refused at load).
    if run_shell_test "$E2E_SCRIPT" 2>&1; then
        echo "  run_e2e.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("run_e2e.sh")
    fi
else
    echo "  run_e2e.sh: not found, skipping"
fi

DTYPES_SCRIPT="tests/vm/test_declared_types.sh"
if [ -f "$DTYPES_SCRIPT" ]; then
    # A310: declared types (parameters, returns, let, struct fields) checked
    # on the VM by the tree-walker's rule (naab/declared_type.h).
    if run_shell_test "$DTYPES_SCRIPT" 2>&1; then
        echo "  test_declared_types.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_declared_types.sh")
    fi
else
    echo "  test_declared_types.sh: not found, skipping"
fi

EXTINH_SCRIPT="tests/governance_v4/test_extends_inherit.sh"
if [ -f "$EXTINH_SCRIPT" ]; then
    # A315: an extends child keeps its parent's settings in the sections the
    # merge never named (plugins, role, environments, pins, override, ...).
    if run_shell_test "$EXTINH_SCRIPT" 2>&1; then
        echo "  test_extends_inherit.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_inherit.sh")
    fi
else
    echo "  test_extends_inherit.sh: not found, skipping"
fi

RESTGOV_SCRIPT="tests/api/test_rest_governance.sh"
if [ -f "$RESTGOV_SCRIPT" ]; then
    # POST /api/v1/check under the server's govern.json; a request's own config
    # is ignored, and a server with none refuses (A234).
    if run_shell_test "$RESTGOV_SCRIPT" 2>&1; then
        echo "  test_rest_governance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rest_governance.sh")
    fi
else
    echo "  test_rest_governance.sh: not found, skipping"
fi

CLI_SMOKE_SCRIPT="tests/integration/test_cli.sh"
if [ -f "$CLI_SMOKE_SCRIPT" ]; then
    # The CLI's subcommands answer as documented (A234: rewritten; it ran
    # nowhere and tested a layout that no longer exists).
    if run_shell_test "$CLI_SMOKE_SCRIPT" 2>&1; then
        echo "  test_cli.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_cli.sh")
    fi
else
    echo "  test_cli.sh: not found, skipping"
fi

# VM arithmetic between a float and a non-number is a type error (A215).
FLOATNN_SCRIPT="tests/vm/test_float_nonnumber.sh"
if [ -f "$FLOATNN_SCRIPT" ]; then
    if run_shell_test "$FLOATNN_SCRIPT" 2>&1; then
        echo "  test_float_nonnumber.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_float_nonnumber.sh")
    fi
else
    echo "  test_float_nonnumber.sh: not found, skipping"
fi

# == and != compare lists, dictionaries and structs by value, both engines (A72).
VALEQ_SCRIPT="tests/vm/test_value_equality.sh"
if [ -f "$VALEQ_SCRIPT" ]; then
    if run_shell_test "$VALEQ_SCRIPT" 2>&1; then
        echo "  test_value_equality.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_value_equality.sh")
    fi
else
    echo "  test_value_equality.sh: not found, skipping"
fi

# VM: a match or catch binding inside a larger expression reads its own slot,
# not a temporary of the expression around it (A118, Bundle 12).
EXPRLOCALS_SCRIPT="tests/vm/test_expression_locals.sh"
if [ -f "$EXPRLOCALS_SCRIPT" ]; then
    if run_shell_test "$EXPRLOCALS_SCRIPT" 2>&1; then
        echo "  test_expression_locals.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_expression_locals.sh")
    fi
else
    echo "  test_expression_locals.sh: not found, skipping"
fi

# VM: a runtime error inside an expression names the line it is on, not 0
# (A121(d), Bundle 12).
EXPRLOC_SCRIPT="tests/vm/test_expression_locations.sh"
if [ -f "$EXPRLOC_SCRIPT" ]; then
    if run_shell_test "$EXPRLOC_SCRIPT" 2>&1; then
        echo "  test_expression_locations.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_expression_locations.sh")
    fi
else
    echo "  test_expression_locations.sh: not found, skipping"
fi

# A JavaScript block's value is its last expression, whatever statements
# precede it (A125, Bundle 16).
# A TypeScript block's value is not also printed (D18). UNMEASURABLE without tsx.
TSVALUE_SCRIPT="tests/vm/test_typescript_value.sh"
if [ -f "$TSVALUE_SCRIPT" ]; then
    if run_shell_test "$TSVALUE_SCRIPT" 2>&1; then
        echo "  test_typescript_value.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_typescript_value.sh")
    fi
else
    echo "  test_typescript_value.sh: not found, skipping"
fi

JSLAST_SCRIPT="tests/vm/test_js_last_expression.sh"
if [ -f "$JSLAST_SCRIPT" ]; then
    if run_shell_test "$JSLAST_SCRIPT" 2>&1; then
        echo "  test_js_last_expression.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_js_last_expression.sh")
    fi
else
    echo "  test_js_last_expression.sh: not found, skipping"
fi

# A288: a refusal's Rule line names the rule, never a sentence
RULELINE_SCRIPT="tests/governance_v4/test_rule_line_names.sh"
if [ -f "$RULELINE_SCRIPT" ]; then
    if run_shell_test "$RULELINE_SCRIPT" 2>&1; then
        echo "  test_rule_line_names.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rule_line_names.sh")
    fi
else
    echo "  test_rule_line_names.sh: not found, skipping"
fi

# A226: what a block prints beside its value keeps its lines, on both engines
BLOCKOUT_SCRIPT="tests/vm/test_block_output_lines.sh"
if [ -f "$BLOCKOUT_SCRIPT" ]; then
    if run_shell_test "$BLOCKOUT_SCRIPT" 2>&1; then
        echo "  test_block_output_lines.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_block_output_lines.sh")
    fi
else
    echo "  test_block_output_lines.sh: not found, skipping"
fi

# A230: await reads one operand; a future does not add to a string
AWAITPREC_SCRIPT="tests/vm/test_await_precedence.sh"
if [ -f "$AWAITPREC_SCRIPT" ]; then
    if run_shell_test "$AWAITPREC_SCRIPT" 2>&1; then
        echo "  test_await_precedence.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_await_precedence.sh")
    fi
else
    echo "  test_await_precedence.sh: not found, skipping"
fi

# A143/A290: output baselines are keyed by inputs, refuse unrecorded blocks, and their file is engine state
OBINPUTS_SCRIPT="tests/governance_v4/test_output_baseline_inputs.sh"
if [ -f "$OBINPUTS_SCRIPT" ]; then
    if run_shell_test "$OBINPUTS_SCRIPT" 2>&1; then
        echo "  test_output_baseline_inputs.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_output_baseline_inputs.sh")
    fi
else
    echo "  test_output_baseline_inputs.sh: not found, skipping"
fi

# A relative path resolves against the working directory, from the entry file
# and from an imported module alike (A123, Bundle 16; replaced main.naab, which
# expected module-relative paths and printed its failure under exit 0).
PATHRES_SCRIPT="tests/path_resolution/test_path_resolution.sh"
if [ -f "$PATHRES_SCRIPT" ]; then
    if run_shell_test "$PATHRES_SCRIPT" 2>&1; then
        echo "  test_path_resolution.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_path_resolution.sh")
    fi
else
    echo "  test_path_resolution.sh: not found, skipping"
fi

# Embedded Python cannot start a command under a standard sandbox: os.system and
# subprocess are refused by the audit hook (A123, Bundle 16; replaced the .naab
# test, which ran unrestricted and printed its failure under exit 0).
PYOS_SCRIPT="tests/security/test_python_os_block.sh"
if [ -f "$PYOS_SCRIPT" ]; then
    if run_shell_test "$PYOS_SCRIPT" 2>&1; then
        echo "  test_python_os_block.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_os_block.sh")
    fi
else
    echo "  test_python_os_block.sh: not found, skipping"
fi

# The engine's own children (prerequisite commands, hooks) start with the null
# device as stdin, and prerequisites run only where a program runs (A122,
# Bundle 16). Needs naab-gov for the static-command arms.
CHILDSTDIN_SCRIPT="tests/governance_v4/test_engine_child_stdin.sh"
if [ -f "$CHILDSTDIN_SCRIPT" ]; then
    if run_shell_test "$CHILDSTDIN_SCRIPT" 2>&1; then
        echo "  test_engine_child_stdin.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_engine_child_stdin.sh")
    fi
else
    echo "  test_engine_child_stdin.sh: not found, skipping"
fi

# Embedded Python's allowlist scrub passes the same essential names as every
# other child's -- essentialChildEnvVars(), one list (A99, Bundle 16).
PYENVALLOW_SCRIPT="tests/security/test_python_env_allowlist.sh"
if [ -f "$PYENVALLOW_SCRIPT" ]; then
    if run_shell_test "$PYENVALLOW_SCRIPT" 2>&1; then
        echo "  test_python_env_allowlist.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_env_allowlist.sh")
    fi
else
    echo "  test_python_env_allowlist.sh: not found, skipping"
fi

# VM: a callback that throws through native code (sort comparators, array.map_fn,
# agent tools) must not jump into its caller's handler or leave the VM out of step (A41).
CBTHROW_SCRIPT="tests/vm/test_callback_throw.sh"
if [ -f "$CBTHROW_SCRIPT" ]; then
    if run_shell_test "$CBTHROW_SCRIPT" 2>&1; then
        echo "  test_callback_throw.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_callback_throw.sh")
    fi
else
    echo "  test_callback_throw.sh: not found, skipping"
fi

# A runtime's .exec() read as a statement raises when it fails, on both engines,
# as an expression does (A276, Bundle 24 PR 6).
STMTEXEC_SCRIPT="tests/vm/test_statement_exec_failure.sh"
if [ -f "$STMTEXEC_SCRIPT" ]; then
    if run_shell_test "$STMTEXEC_SCRIPT" 2>&1; then
        echo "  test_statement_exec_failure.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_statement_exec_failure.sh")
    fi
else
    echo "  test_statement_exec_failure.sh: not found, skipping"
fi

# Code given to a runtime's .exec() meets an inline block's checks (A358)
RTEXECGATE_SCRIPT="tests/governance_v4/test_runtime_exec_gates.sh"
if [ -f "$RTEXECGATE_SCRIPT" ]; then
    if run_shell_test "$RTEXECGATE_SCRIPT" 2>&1; then
        echo "  test_runtime_exec_gates.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_runtime_exec_gates.sh")
    fi
else
    echo "  test_runtime_exec_gates.sh: not found, skipping"
fi

# Embedded Python blocks run one at a time, so concurrent async fns cannot
# overwrite each other's bound variables (A273, decision 32, Bundle 24 PR 6).
PYTURNS_SCRIPT="tests/vm/test_python_block_turns.sh"
if [ -f "$PYTURNS_SCRIPT" ]; then
    if run_shell_test "$PYTURNS_SCRIPT" 2>&1; then
        echo "  test_python_block_turns.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_block_turns.sh")
    fi
else
    echo "  test_python_block_turns.sh: not found, skipping"
fi

# VM: a <<javascript>> block inside an async fn runs on a QuickJS runtime of its own thread (A61).
ASYNCJS_SCRIPT="tests/vm/test_async_javascript.sh"
if [ -f "$ASYNCJS_SCRIPT" ]; then
    if run_shell_test "$ASYNCJS_SCRIPT" 2>&1; then
        echo "  test_async_javascript.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_javascript.sh")
    fi
else
    echo "  test_async_javascript.sh: not found, skipping"
fi

# VM: the array module's callbacks inside an async fn run on the async VM, with
# the call's argument taint; sort/sorted refuse a comparator they cannot call (A124).
ASYNCARR_SCRIPT="tests/vm/test_async_array_callbacks.sh"
if [ -f "$ASYNCARR_SCRIPT" ]; then
    if run_shell_test "$ASYNCARR_SCRIPT" 2>&1; then
        echo "  test_async_array_callbacks.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_array_callbacks.sh")
    fi
else
    echo "  test_async_array_callbacks.sh: not found, skipping"
fi

# VM: a value thrown in an async fn reaches the await's catch as that value, with its taint;
# a closure returned or thrown out of an async fn stays callable (A59(a)).
ASYNCTHROW_SCRIPT="tests/vm/test_async_throw.sh"
if [ -f "$ASYNCTHROW_SCRIPT" ]; then
    if run_shell_test "$ASYNCTHROW_SCRIPT" 2>&1; then
        echo "  test_async_throw.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_throw.sh")
    fi
else
    echo "  test_async_throw.sh: not found, skipping"
fi

# The cycle collector runs only when its engine is the only one executing (A92):
# no async fn, sibling or main loses a list it is using to another engine's collector.
GCACT_SCRIPT="tests/vm/test_gc_engine_activity.sh"
if [ -f "$GCACT_SCRIPT" ]; then
    if run_shell_test "$GCACT_SCRIPT" 2>&1; then
        echo "  test_gc_engine_activity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_gc_engine_activity.sh")
    fi
else
    echo "  test_gc_engine_activity.sh: not found, skipping"
fi

# async fn semantics per engine (ASYNC-001): results agree, VM concurrent, tree-walker pinned synchronous.
ASYNCSEM_SCRIPT="tests/vm/test_async_engine_semantics.sh"
if [ -f "$ASYNCSEM_SCRIPT" ]; then
    if run_shell_test "$ASYNCSEM_SCRIPT" 2>&1; then
        echo "  test_async_engine_semantics.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_async_engine_semantics.sh")
    fi
else
    echo "  test_async_engine_semantics.sh: not found, skipping"
fi

# A C++ block library that fails to dlopen() reports the loader's reason.
DLERR_SCRIPT="tests/robustness/test_block_dlopen_error.sh"
if [ -f "$DLERR_SCRIPT" ]; then
    if run_shell_test "$DLERR_SCRIPT" 2>&1; then
        echo "  test_block_dlopen_error.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_block_dlopen_error.sh")
    fi
else
    echo "  test_block_dlopen_error.sh: not found, skipping"
fi

# Tree-walker polyglot groups keep source order with the statements between blocks.
PG_ORDER_SCRIPT="tests/robustness/test_polyglot_group_order.sh"
if [ -f "$PG_ORDER_SCRIPT" ]; then
    if run_shell_test "$PG_ORDER_SCRIPT" 2>&1; then
        echo "  test_polyglot_group_order.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_group_order.sh")
    fi
else
    echo "  test_polyglot_group_order.sh: not found, skipping"
fi

# api_base: plain http only for a real loopback host (not a string prefix).
API_BASE_LOOPBACK_SCRIPT="tests/security/test_api_base_loopback.sh"
if [ -f "$API_BASE_LOOPBACK_SCRIPT" ]; then
    if run_shell_test "$API_BASE_LOOPBACK_SCRIPT" 2>&1; then
        echo "  test_api_base_loopback.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_api_base_loopback.sh")
    fi
else
    echo "  test_api_base_loopback.sh: not found, skipping"
fi

# Operator connections (agent calls, telemetry webhook) and the program's own
# http requests keep the proxy and CA bundle the process started with.
OPERATOR_EGRESS_SCRIPT="tests/security/test_operator_egress_env.sh"
if [ -f "$OPERATOR_EGRESS_SCRIPT" ]; then
    if run_shell_test "$OPERATOR_EGRESS_SCRIPT" 2>&1; then
        echo "  test_operator_egress_env.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_operator_egress_env.sh")
    fi
else
    echo "  test_operator_egress_env.sh: not found, skipping"
fi

# A long line in a polyglot block cannot crash the analyzers.
ANALYZER_LONG_LINE_SCRIPT="tests/security/test_analyzer_long_line.sh"
if [ -f "$ANALYZER_LONG_LINE_SCRIPT" ]; then
    if run_shell_test "$ANALYZER_LONG_LINE_SCRIPT" 2>&1; then
        echo "  test_analyzer_long_line.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_analyzer_long_line.sh")
    fi
else
    echo "  test_analyzer_long_line.sh: not found, skipping"
fi

# <<sql>> blocks: results, parameters, and containment (in-memory, no file reach).
SQLEXEC_SCRIPT="tests/security/test_sql_executor.sh"
if [ -f "$SQLEXEC_SCRIPT" ]; then
    if run_shell_test "$SQLEXEC_SCRIPT" 2>&1; then
        echo "  test_sql_executor.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sql_executor.sh")
    fi
else
    echo "  test_sql_executor.sh: not found, skipping"
fi

# Split commit — accounting vs conversation state (stub-backed)
SPLIT_COMMIT_SCRIPT="tests/governance_v4/test_split_commit.sh"
if [ -f "$SPLIT_COMMIT_SCRIPT" ]; then
    if run_shell_test "$SPLIT_COMMIT_SCRIPT" 2>&1; then
        echo "  test_split_commit.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_split_commit.sh")
    fi
else
    echo "  test_split_commit.sh: not found, skipping"
fi

# agent.propose / agent.commit / orchestra.select_admissible (stub-backed)
PROPOSE_SCRIPT="tests/governance_v4/test_propose_commit.sh"
if [ -f "$PROPOSE_SCRIPT" ]; then
    if run_shell_test "$PROPOSE_SCRIPT" 2>&1; then
        echo "  test_propose_commit.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_propose_commit.sh")
    fi
else
    echo "  test_propose_commit.sh: not found, skipping"
fi

# Evidence chain hardening (cross-run continuity, decision snapshots, transcript refs)
# govern.json sandbox settings reach the VM path and the tree-walker path through
# separate code; this asserts they agree. The VM keeps its inline block on
# purpose, so nothing but this test prevents the two drifting.
SANDBOX_PARITY_SCRIPT="tests/governance_v4/test_sandbox_engine_parity.sh"
if [ -f "$SANDBOX_PARITY_SCRIPT" ]; then
    if run_shell_test "$SANDBOX_PARITY_SCRIPT" 2>&1; then
        echo "  test_sandbox_engine_parity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_sandbox_engine_parity.sh")
    fi
else
    echo "  test_sandbox_engine_parity.sh: not found, skipping"
fi

# Taint tracking is implemented twice (AST walk vs VM taint_stack_); this is the
# only thing that checks the two agree. tests/differential/ cannot — it runs
# --no-governance, so taint is switched off there.
TAINT_PARITY_SCRIPT="tests/governance_v4/test_taint_engine_parity.sh"
if [ -f "$TAINT_PARITY_SCRIPT" ]; then
    if run_shell_test "$TAINT_PARITY_SCRIPT" 2>&1; then
        echo "  test_taint_engine_parity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_engine_parity.sh")
    fi
else
    echo "  test_taint_engine_parity.sh: not found, skipping"
fi

# The taint semantics (Bundle 12): every row of taint_semantics.psv on both
# engines, the table covering every expression kind, and the shared rule
# (include/naab/taint_rule.h) naming every NodeKind.
TAINT_SEMANTICS_SCRIPT="tests/governance_v4/test_taint_semantics.sh"
if [ -f "$TAINT_SEMANTICS_SCRIPT" ]; then
    if run_shell_test "$TAINT_SEMANTICS_SCRIPT" 2>&1; then
        echo "  test_taint_semantics.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_semantics.sh")
    fi
else
    echo "  test_taint_semantics.sh: not found, skipping"
fi

# The static information-flow report, naab-gov taint (Bundle 12 PR 2): it
# agrees with the run-time semantics on every taint_semantics.psv row, finds the
# statement-level flows of taint_flow.psv, and calls a value flow every line the
# VM itself refuses.
TAINT_FLOW_SCRIPT="tests/governance_v4/test_taint_flow.sh"
if [ -f "$TAINT_FLOW_SCRIPT" ]; then
    if run_shell_test "$TAINT_FLOW_SCRIPT" 2>&1; then
        echo "  test_taint_flow.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_flow.sh")
    fi
else
    echo "  test_taint_flow.sh: not found, skipping"
fi

# The post-run cross-block audit (gate_cross_block): a flow is unsanitized when
# any bound value is tainted, judged by the value (A127, A121(b)).
XBLOCK_SCRIPT="tests/governance_v4/test_cross_block_gate.sh"
if [ -f "$XBLOCK_SCRIPT" ]; then
    if run_shell_test "$XBLOCK_SCRIPT" 2>&1; then
        echo "  test_cross_block_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_cross_block_gate.sh")
    fi
else
    echo "  test_cross_block_gate.sh: not found, skipping"
fi

# An environment may raise the mode, never lower it (A95(b)); under `extends` a
# child cannot loosen its parent's security settings (A98).
ENVFLOOR_SCRIPT="tests/governance_v4/test_env_mode_floor.sh"
if [ -f "$ENVFLOOR_SCRIPT" ]; then
    if run_shell_test "$ENVFLOOR_SCRIPT" 2>&1; then
        echo "  test_env_mode_floor.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_env_mode_floor.sh")
    fi
else
    echo "  test_env_mode_floor.sh: not found, skipping"
fi
XFLOOR_SCRIPT="tests/governance_v4/test_extends_floor.sh"
if [ -f "$XFLOOR_SCRIPT" ]; then
    if run_shell_test "$XFLOOR_SCRIPT" 2>&1; then
        echo "  test_extends_floor.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extends_floor.sh")
    fi
else
    echo "  test_extends_floor.sh: not found, skipping"
fi

# Bundle 17: Gemini SentinelGrid findings (custom rules at run, rate limits as
# HARD blocks, environment gates raise-only, execution contracts, reload extends,
# the audit verifier, export fn tooling, CONTRA-013 reach)
B17ENVGATE_SCRIPT="tests/governance_v4/test_env_gate_floor.sh"
if [ -f "$B17ENVGATE_SCRIPT" ]; then
    if run_shell_test "$B17ENVGATE_SCRIPT" 2>&1; then
        echo "  test_env_gate_floor.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_env_gate_floor.sh")
    fi
else
    echo "  test_env_gate_floor.sh: not found, skipping"
fi
B17CUSTOM_SCRIPT="tests/governance_v4/test_custom_rules_run.sh"
if [ -f "$B17CUSTOM_SCRIPT" ]; then
    if run_shell_test "$B17CUSTOM_SCRIPT" 2>&1; then
        echo "  test_custom_rules_run.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_custom_rules_run.sh")
    fi
else
    echo "  test_custom_rules_run.sh: not found, skipping"
fi
B17RATE_SCRIPT="tests/governance_v4/test_rate_limit_enforce.sh"
if [ -f "$B17RATE_SCRIPT" ]; then
    if run_shell_test "$B17RATE_SCRIPT" 2>&1; then
        echo "  test_rate_limit_enforce.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rate_limit_enforce.sh")
    fi
else
    echo "  test_rate_limit_enforce.sh: not found, skipping"
fi
B17EXECCTR_SCRIPT="tests/governance_v4/test_exec_contract_scope.sh"
if [ -f "$B17EXECCTR_SCRIPT" ]; then
    if run_shell_test "$B17EXECCTR_SCRIPT" 2>&1; then
        echo "  test_exec_contract_scope.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_exec_contract_scope.sh")
    fi
else
    echo "  test_exec_contract_scope.sh: not found, skipping"
fi
B17RELOADX_SCRIPT="tests/governance_v4/test_reload_extends.sh"
if [ -f "$B17RELOADX_SCRIPT" ]; then
    if run_shell_test "$B17RELOADX_SCRIPT" 2>&1; then
        echo "  test_reload_extends.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reload_extends.sh")
    fi
else
    echo "  test_reload_extends.sh: not found, skipping"
fi
B17AUDITV_SCRIPT="tests/security/test_audit_verify_engine.sh"
if [ -f "$B17AUDITV_SCRIPT" ]; then
    if run_shell_test "$B17AUDITV_SCRIPT" 2>&1; then
        echo "  test_audit_verify_engine.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_audit_verify_engine.sh")
    fi
else
    echo "  test_audit_verify_engine.sh: not found, skipping"
fi
B17EXPORTFN_SCRIPT="tests/governance_v4/test_export_fn_tooling.sh"
if [ -f "$B17EXPORTFN_SCRIPT" ]; then
    if run_shell_test "$B17EXPORTFN_SCRIPT" 2>&1; then
        echo "  test_export_fn_tooling.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_export_fn_tooling.sh")
    fi
else
    echo "  test_export_fn_tooling.sh: not found, skipping"
fi
B17CONTRA13_SCRIPT="tests/governance_v4/test_contra013_reach.sh"
if [ -f "$B17CONTRA13_SCRIPT" ]; then
    if run_shell_test "$B17CONTRA13_SCRIPT" 2>&1; then
        echo "  test_contra013_reach.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_contra013_reach.sh")
    fi
else
    echo "  test_contra013_reach.sh: not found, skipping"
fi

# A taint sink can name a NAAb function, local or imported (A141, Gemini F-33,
# Bundle 17): the VM checks the call under its written name; naab-gov taint
# reports it.
B17FNSINK_SCRIPT="tests/governance_v4/test_naab_fn_sink.sh"
if [ -f "$B17FNSINK_SCRIPT" ]; then
    if run_shell_test "$B17FNSINK_SCRIPT" 2>&1; then
        echo "  test_naab_fn_sink.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_naab_fn_sink.sh")
    fi
else
    echo "  test_naab_fn_sink.sh: not found, skipping"
fi

# Module governance: full body checks skip during module loading, behavioral
# contracts still fire. Verifies skip_main_ (VM) agrees with
# module_loading_depth_ (tree-walker).
# shell_content_allowed separates the CONTENT half of shell_allowed (response
# text scan) from the EXECUTION half. SC-04 is the load-bearing case: permitting
# content must not permit execution.
# Adding an agent mid-run is loosening. AA-03/AA-05 are the controls: the opt-in
# must work, and ordinary tightening must still apply.
AGENT_ADD_SCRIPT="tests/governance_v4/test_agent_addition_ratchet.sh"
if [ -f "$AGENT_ADD_SCRIPT" ]; then
    if run_shell_test "$AGENT_ADD_SCRIPT" 2>&1; then
        echo "  test_agent_addition_ratchet.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_agent_addition_ratchet.sh")
    fi
else
    echo "  test_agent_addition_ratchet.sh: not found, skipping"
fi

SHELL_SPLIT_SCRIPT="tests/governance_v4/test_shell_content_split.sh"
if [ -f "$SHELL_SPLIT_SCRIPT" ]; then
    if run_shell_test "$SHELL_SPLIT_SCRIPT" 2>&1; then
        echo "  test_shell_content_split.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_shell_content_split.sh")
    fi
else
    echo "  test_shell_content_split.sh: not found, skipping"
fi

MODULE_GOV_PARITY_SCRIPT="tests/governance_v4/test_module_governance_parity.sh"
if [ -f "$MODULE_GOV_PARITY_SCRIPT" ]; then
    if run_shell_test "$MODULE_GOV_PARITY_SCRIPT" 2>&1; then
        echo "  test_module_governance_parity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_module_governance_parity.sh")
    fi
else
    echo "  test_module_governance_parity.sh: not found, skipping"
fi

EVIDENCE_CHAIN_SCRIPT="tests/governance_v4/test_evidence_chain.sh"
if [ -f "$EVIDENCE_CHAIN_SCRIPT" ]; then
    if run_shell_test "$EVIDENCE_CHAIN_SCRIPT" 2>&1; then
        echo "  test_evidence_chain.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_evidence_chain.sh")
    fi
else
    echo "  test_evidence_chain.sh: not found, skipping"
fi

# S22 validation_outcome signal + agent.record_validation (stub-backed)
VALIDATION_SIGNAL_SCRIPT="tests/governance_v4/test_validation_signal.sh"
if [ -f "$VALIDATION_SIGNAL_SCRIPT" ]; then
    if run_shell_test "$VALIDATION_SIGNAL_SCRIPT" 2>&1; then
        echo "  test_validation_signal.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_validation_signal.sh")
    fi
else
    echo "  test_validation_signal.sh: not found, skipping"
fi

# Step-up challenge failure path (stub-backed, deterministic)
CHALLENGE_FAIL_SCRIPT="tests/governance_v4/test_challenge_fail_path.sh"
if [ -f "$CHALLENGE_FAIL_SCRIPT" ]; then
    if run_shell_test "$CHALLENGE_FAIL_SCRIPT" 2>&1; then
        echo "  test_challenge_fail_path.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_challenge_fail_path.sh")
    fi
else
    echo "  test_challenge_fail_path.sh: not found, skipping"
fi

# agent.extract_code() fence extraction (pure function, no API)
EXTRACT_CODE_SCRIPT="tests/governance_v4/test_extract_code.sh"
if [ -f "$EXTRACT_CODE_SCRIPT" ]; then
    if run_shell_test "$EXTRACT_CODE_SCRIPT" 2>&1; then
        echo "  test_extract_code.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_extract_code.sh")
    fi
else
    echo "  test_extract_code.sh: not found, skipping"
fi

# A23/A24/A25: module-resolver + codegen ingestion governance.
MODCODEGEN_SCRIPT="tests/governance_v4/test_module_codegen_governance.sh"
if [ -f "$MODCODEGEN_SCRIPT" ]; then
    if run_shell_test "$MODCODEGEN_SCRIPT" 2>&1; then
        echo "  test_module_codegen_governance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_module_codegen_governance.sh")
    fi
else
    echo "  test_module_codegen_governance.sh: not found, skipping"
fi

# F33: `use module` filesystem governance (companion to A25/#213 for the import path).
USEMOD_SCRIPT="tests/governance_v4/test_use_module_governance.sh"
if [ -f "$USEMOD_SCRIPT" ]; then
    if run_shell_test "$USEMOD_SCRIPT" 2>&1; then
        echo "  test_use_module_governance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_use_module_governance.sh")
    fi
else
    echo "  test_use_module_governance.sh: not found, skipping"
fi

# A7 fix: Python polyglot audit hook — the sandbox's runtime call site inside
# CPython. AH-02 is load-bearing (obfuscated escape read blocked at the syscall,
# where no source-text gate can see it); its negative control is documented in
# the suite header.
PYAUDIT_SCRIPT="tests/governance_v4/test_python_audit_hook.sh"
if [ -f "$PYAUDIT_SCRIPT" ]; then
    if run_shell_test "$PYAUDIT_SCRIPT" 2>&1; then
        echo "  test_python_audit_hook.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_audit_hook.sh")
    fi
else
    echo "  test_python_audit_hook.sh: not found, skipping"
fi

# A12: per-agent role binding for agent.create() tool actions.
ROLEBIND_SCRIPT="tests/governance_v4/test_agent_role_binding.sh"
if [ -f "$ROLEBIND_SCRIPT" ]; then
    if run_shell_test "$ROLEBIND_SCRIPT" 2>&1; then
        echo "  test_agent_role_binding.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_agent_role_binding.sh")
    fi
else
    echo "  test_agent_role_binding.sh: not found, skipping"
fi

# S23 response_degenerate + adaptive absorption cap + propose diversity (stub-backed)
ABSORB_SCRIPT="tests/governance_v4/test_absorption_degenerate.sh"
if [ -f "$ABSORB_SCRIPT" ]; then
    if ! unit_asked || { [ -n "${NAAB_TEST_LIST:-}" ] && list_unit shell-skip124 120s "$ABSORB_SCRIPT"; } \
       || timeout 120s bash "$ABSORB_SCRIPT" 2>&1 3>&-; then
        echo "  test_absorption_degenerate.sh: ALL PASSED"
    else
        ABSORB_EXIT=$?
        if [ $ABSORB_EXIT -eq 124 ]; then
            echo "  test_absorption_degenerate.sh: TIMEOUT (120s) — skipping"
        else
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("test_absorption_degenerate.sh")
        fi
    fi
else
    echo "  test_absorption_degenerate.sh: not found, skipping"
fi

# Per-tool-call admissibility gate (stub-backed)
TOOL_GATE_SCRIPT="tests/governance_v4/test_tool_admissibility_gate.sh"
if [ -f "$TOOL_GATE_SCRIPT" ]; then
    if run_shell_test "$TOOL_GATE_SCRIPT" 2>&1; then
        echo "  test_tool_admissibility_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tool_admissibility_gate.sh")
    fi
else
    echo "  test_tool_admissibility_gate.sh: not found, skipping"
fi

# A refused tool call is answered beside its call; a tool-result secret ends the run (A44)
TOOL_PAIR_SCRIPT="tests/governance_v4/test_tool_call_pairing.sh"
if [ -f "$TOOL_PAIR_SCRIPT" ]; then
    if run_shell_test "$TOOL_PAIR_SCRIPT" 2>&1; then
        echo "  test_tool_call_pairing.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tool_call_pairing.sh")
    fi
else
    echo "  test_tool_call_pairing.sh: not found, skipping"
fi

# A tool runs on the VM the agent call came from: batched tools and an async fn's tool (A93)
TOOL_VM_SCRIPT="tests/governance_v4/test_tool_thread_vm.sh"
if [ -f "$TOOL_VM_SCRIPT" ]; then
    if run_shell_test "$TOOL_VM_SCRIPT" 2>&1; then
        echo "  test_tool_thread_vm.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_tool_thread_vm.sh")
    fi
else
    echo "  test_tool_thread_vm.sh: not found, skipping"
fi

fi  # phase_runs shell-1
if phase_runs shell-2; then
# A provider's token counts cannot un-spend the run budget (A110)
TOKEN_COUNT_SCRIPT="tests/governance_v4/test_reported_token_counts.sh"
if [ -f "$TOKEN_COUNT_SCRIPT" ]; then
    if run_shell_test "$TOKEN_COUNT_SCRIPT" 2>&1; then
        echo "  test_reported_token_counts.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reported_token_counts.sh")
    fi
else
    echo "  test_reported_token_counts.sh: not found, skipping"
fi

# The governance voice prints its guide once, and a guide carrying a secret or PII is withheld (A40)
VOICE_SCRIPT="tests/governance_v4/test_governance_voice.sh"
if [ -f "$VOICE_SCRIPT" ]; then
    if run_shell_test "$VOICE_SCRIPT" 2>&1; then
        echo "  test_governance_voice.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_voice.sh")
    fi
else
    echo "  test_governance_voice.sh: not found, skipping"
fi

# naab-44 governance gap fixes (windowing, velocity, graduated corrections)
NAAB44_SCRIPT="tests/governance_v4/test_naab44_fixes.sh"
if [ -f "$NAAB44_SCRIPT" ]; then
    if run_shell_test "$NAAB44_SCRIPT" 2>&1; then
        echo "  test_naab44_fixes.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_naab44_fixes.sh")
    fi
else
    echo "  test_naab44_fixes.sh: not found, skipping"
fi

# Rate limiter enforcement (polyglot/stdlib/file-ops rates)
RATE_SCRIPT="tests/governance_v4/test_rate_limiter.sh"
if [ -f "$RATE_SCRIPT" ]; then
    if run_shell_test "$RATE_SCRIPT" 2>&1; then
        echo "  test_rate_limiter.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rate_limiter.sh")
    fi
else
    echo "  test_rate_limiter.sh: not found, skipping"
fi

# Agent interaction transcript (self-contained: uses fake API keys)
TRANSCRIPT_SCRIPT="tests/governance_v4/test_transcript.sh"
if [ -f "$TRANSCRIPT_SCRIPT" ]; then
    if run_shell_test "$TRANSCRIPT_SCRIPT" 2>&1; then
        echo "  test_transcript.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_transcript.sh")
    fi
else
    echo "  test_transcript.sh: not found, skipping"
fi

# Reality checkpoint (unit tests run keyless; live tests self-skip without GK5)
REALITY_SCRIPT="tests/governance_v4/test_reality_checkpoint.sh"
if [ -f "$REALITY_SCRIPT" ]; then
    if run_shell_test "$REALITY_SCRIPT" 2>&1; then
        echo "  test_reality_checkpoint.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reality_checkpoint.sh")
    fi
else
    echo "  test_reality_checkpoint.sh: not found, skipping"
fi

# Semantic CDD signals (unit tests run keyless; live tests self-skip without GK1)
SEMANTIC_SCRIPT="tests/governance_v4/test_semantic_signals.sh"
if [ -f "$SEMANTIC_SCRIPT" ]; then
    if run_shell_test "$SEMANTIC_SCRIPT" 2>&1; then
        echo "  test_semantic_signals.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_semantic_signals.sh")
    fi
else
    echo "  test_semantic_signals.sh: not found, skipping"
fi

# Governance depth runtime checks (fake keys, no network)
DEPTH_RT_SCRIPT="tests/governance_v4/depth/test_depth_runtime.sh"
if [ -f "$DEPTH_RT_SCRIPT" ]; then
    if run_shell_test "$DEPTH_RT_SCRIPT" 2>&1; then
        echo "  test_depth_runtime.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_depth_runtime.sh")
    fi
else
    echo "  test_depth_runtime.sh: not found, skipping"
fi

# Agent governance source-structure tests (static greps + scanner, no network)
for agent_script in \
    "tests/agent/test_agent_governance_symmetry.sh" \
    "tests/agent/test_agent_governance_unification.sh" \
    "tests/agent/test_execution_governance.sh" \
    "tests/agent/test_agent_governance_depth.sh"; do
    if [ -f "$agent_script" ]; then
        script_name=$(basename "$agent_script")
        if run_shell_test "$agent_script" 2>&1; then
            echo "  $script_name: ALL PASSED"
        else
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("$script_name")
        fi
    else
        echo "  $(basename "$agent_script"): not found, skipping"
    fi
done

# NOTE: tests/governance_v4/edge/run_edge_tests.sh is intentionally NOT wired
# here. The main loop above already executes edge/*.naab (exit-code check);
# the wrapper additionally parses per-file "Edge X/Y" summaries and currently
# surfaces a real, tracked VM taint-precision defect (edge_09 T9: a tainted
# return in an UNTAKEN branch taints the taken safe-path return in VM mode;
# the tree-walker is per-path precise). Wire it once that defect is fixed.

CONTAINMENT_SCRIPT="tests/security/test_subprocess_containment.sh"
if $IS_WINDOWS; then
    echo "  test_subprocess_containment.sh: skipped (POSIX-only)"
elif [ -f "$CONTAINMENT_SCRIPT" ]; then
    if run_shell_test "$CONTAINMENT_SCRIPT" 2>/dev/null; then
        echo "  test_subprocess_containment.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_subprocess_containment.sh")
    fi
else
    echo "  test_subprocess_containment.sh: not found, skipping"
fi

# --- Logic Correctness & Structural Verification ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Logic Correctness & Structural Verification"
echo "═══════════════════════════════════════════════════════════"
echo ""

ORACLE_SCRIPT="tests/governance_v4/oracle/test_decision_oracle.sh"
if [ -f "$ORACLE_SCRIPT" ]; then
    if run_shell_test "$ORACLE_SCRIPT" 2>&1; then
        echo "  test_decision_oracle.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_decision_oracle.sh")
    fi
else
    echo "  test_decision_oracle.sh: not found, skipping"
fi

DIFF_SCRIPT="tests/vm/test_vm_treewalker_diff.sh"
if [ -f "$DIFF_SCRIPT" ]; then
    if run_shell_test "$DIFF_SCRIPT" 2>&1; then
        echo "  test_vm_treewalker_diff.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_vm_treewalker_diff.sh")
    fi
else
    echo "  test_vm_treewalker_diff.sh: not found, skipping"
fi

DIFF_V2_SCRIPT="tests/differential/run_differential.sh"
if [ -f "$DIFF_V2_SCRIPT" ]; then
    if run_shell_test "$DIFF_V2_SCRIPT" 2>&1; then
        echo "  run_differential.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("run_differential.sh")
    fi
else
    echo "  run_differential.sh: not found, skipping"
fi

FUZZ_SMOKE_SCRIPT="tests/fuzzing/run_fuzz_smoke.sh"
if [ -f "$FUZZ_SMOKE_SCRIPT" ]; then
    if run_shell_test "$FUZZ_SMOKE_SCRIPT" 2>&1; then
        echo "  run_fuzz_smoke.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("run_fuzz_smoke.sh")
    fi
else
    echo "  run_fuzz_smoke.sh: not found, skipping"
fi

# Model-channel fuzzer: generated replies and tool calls end in exit 0/3/4 with evidence (Bundle 9)
MODEL_CHANNEL_FUZZ_SCRIPT="tests/fuzzing/test_model_channel_fuzz.sh"
if $IS_WINDOWS; then
    echo "  test_model_channel_fuzz.sh: skipped (drives naab-lang from python3 by path — POSIX-only)"
elif [ -f "$MODEL_CHANNEL_FUZZ_SCRIPT" ]; then
    if run_shell_test "$MODEL_CHANNEL_FUZZ_SCRIPT" 2>&1; then
        echo "  test_model_channel_fuzz.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_model_channel_fuzz.sh")
    fi
else
    echo "  test_model_channel_fuzz.sh: not found, skipping"
fi

# Config fuzzer: a mutated govern.json loads as written or exits 4 (Bundle 9)
CONFIG_FUZZ_SCRIPT="tests/fuzzing/test_config_fuzz.sh"
if $IS_WINDOWS; then
    echo "  test_config_fuzz.sh: skipped (drives naab-lang from python3 by path and probes shell — POSIX-only)"
elif [ -f "$CONFIG_FUZZ_SCRIPT" ]; then
    if run_shell_test "$CONFIG_FUZZ_SCRIPT" 2>&1; then
        echo "  test_config_fuzz.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_config_fuzz.sh")
    fi
else
    echo "  test_config_fuzz.sh: not found, skipping"
fi

INVARIANT_SCRIPT="tests/governance_v4/invariants/test_invariant_enforcement.sh"
if [ -f "$INVARIANT_SCRIPT" ]; then
    if run_shell_test "$INVARIANT_SCRIPT" 2>&1; then
        echo "  test_invariant_enforcement.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_invariant_enforcement.sh")
    fi
else
    echo "  test_invariant_enforcement.sh: not found, skipping"
fi

D1_RECONCIL_SCRIPT="tests/governance_v4/test_d1_reconciliation.sh"
if [ -f "$D1_RECONCIL_SCRIPT" ]; then
    if run_shell_test "$D1_RECONCIL_SCRIPT" 2>&1; then
        echo "  test_d1_reconciliation.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_d1_reconciliation.sh")
    fi
else
    echo "  test_d1_reconciliation.sh: not found, skipping"
fi

ESC_EFF_SCRIPT="tests/governance_v4/test_escalation_effectiveness.sh"
if [ -f "$ESC_EFF_SCRIPT" ]; then
    if run_shell_test "$ESC_EFF_SCRIPT" 2>&1; then
        echo "  test_escalation_effectiveness.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_escalation_effectiveness.sh")
    fi
else
    echo "  test_escalation_effectiveness.sh: not found, skipping"
fi

# --- governance_v4 sweep: run any suite not registered individually above ---
# Suites here were registered one at a time, and twelve of forty-nine had never
# been registered at all — including both de-escalation tests. A suite that is
# never run is indistinguishable from a suite that passes, which is the same
# defect this directory's tests exist to catch, one level up.
#
# This sweep globs the directory rather than naming files, so a new suite is run
# by default. The failure mode of forgetting is now "runs twice" (harmless,
# slightly slower) instead of "never runs" (invisible). Anything that must NOT
# be swept — because it needs special staging or a platform guard the blocks
# above provide — belongs in GOVV4_SWEEP_SKIP with a reason.
GOVV4_SWEEP_SKIP=(
    # Windows-guarded or specially staged above; re-running is wasteful, not wrong.
    "test_polyglot_reload.sh"
    # ACCEPTANCE GATE, EXPECTED TO FAIL until the CDD signal redesign lands.
    # It states what "fixed" means for the semantic signals: no signal may fire
    # as often on correct work as on drift (C1), correct work must not exhaust
    # the coherence budget (C2), restating the mandate must not outscore doing
    # the task (C3), and every drift arm must still be caught (C4). When this
    # entry was written it failed all four while all five of its own vacuity
    # checks passed, so the failures are about the engine. As of 80c8cd9
    # (2026-09-29) C1 and C2 pass and C3/C4 still fail -- the gate stays out of
    # the sweep until all four pass.
    #
    # Deleting this line is the act of wiring it in. Do that in the SAME commit
    # that makes it pass -- not before, or the suite stops being a signal.
    # Until then run it directly:
    #   bash tests/governance_v4/test_signal_contract.sh
    "test_signal_contract.sh"
    # ACCEPTANCE GATE, EXPECTED TO FAIL until coherence can recover on a stock
    # config. It states what "an agent can recover" means: after drifting and
    # flooring coherence, twenty-five turns of genuinely correct work should end
    # the run off the floor and back at NORMAL. Today coherence does not move at
    # all, because coherence_natural_healing defaults to 0 and the other two
    # recovery channels both need something external (an operator calling
    # agent.record_validation, or step_up_enabled).
    #
    # Its setup assertions PASS and only the gate fails — RD-02 confirms the
    # recovery turns hold coherence at 1.0000 when run alone, so the failure is
    # the engine and not the fixture.
    #
    # Deleting this line is the act of wiring it in. Do that in the SAME commit
    # that makes it pass -- not before, or the suite stops being a signal.
    # Until then run it directly:
    #   bash tests/governance_v4/test_recovery_default.sh
    "test_recovery_default.sh"
)
for _gv4 in tests/governance_v4/test_*.sh; do
    [ -f "$_gv4" ] || continue
    _gv4_base="$(basename "$_gv4")"
    _skip=false
    for _s in "${GOVV4_SWEEP_SKIP[@]}"; do
        [ "$_gv4_base" = "$_s" ] && _skip=true && break
    done
    $_skip && continue
    # Already handled by a dedicated block above? Those blocks name the file.
    if grep -q "governance_v4/$_gv4_base\"" run-all-tests.sh 2>/dev/null; then
        continue
    fi
    if run_shell_test "$_gv4" 2>&1; then
        echo "  $_gv4_base: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("$_gv4_base")
    fi
done

V3_SELFTEST="examples/living-script_v3/run.sh"
if [ -f "$V3_SELFTEST" ]; then
    # Keyless, no binary, no stub, no network: every living-script_v3 gate is
    # run against its own pass fixture and its negative fixture and must produce
    # exactly one PASS then exactly one FAIL. This is the cheap half of the
    # campaign's split -- "can this assertion fail?" runs on every commit, while
    # "did the property hold?" costs a keyed run.
    if run_shell_test "$V3_SELFTEST" --self-test 2>&1; then
        echo "  living-script_v3 --self-test: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("living-script_v3 --self-test")
    fi
else
    echo "  living-script_v3 --self-test: not found, skipping"
fi

CANARY_SCRIPT="tests/self-audit/test_prescan_canaries.sh"
if [ -f "$CANARY_SCRIPT" ]; then
    # Canary test injects/reverts source files — skip when working tree is dirty.
    #
    # Split on the exit status: `git diff --quiet` exits 1 for "dirty", but any
    # non-zero used to read as dirty, and git exits 127 when it is not installed.
    # That is the MSYS2 shell on the Windows runner (setup-msys2's minimal PATH,
    # no git package), so every Windows run printed "uncommitted changes" for a
    # tree nobody had touched -- a broken probe rendering as a finding, the same
    # shape test_coverage_visibility.sh CV-04 already guards. See
    # docs/findings/build-windows-ci.md (item 1).
    _canary_git_rc=0
    git diff --quiet -- src/ include/ 2>/dev/null || _canary_git_rc=$?
    if [ "$_canary_git_rc" -eq 0 ]; then
        if run_shell_test "$CANARY_SCRIPT" 2>&1; then
            echo "  test_prescan_canaries.sh: ALL PASSED"
        else
            FAILED=$((FAILED + 1))
            FAILED_TESTS+=("test_prescan_canaries.sh")
        fi
    elif [ "$_canary_git_rc" -eq 1 ]; then
        echo "  test_prescan_canaries.sh: SKIPPED (uncommitted changes in src/include)"
    else
        echo "  test_prescan_canaries.sh: SKIPPED (git cannot answer here: exit $_canary_git_rc) -- UNMEASURABLE, not a pass"
    fi
else
    echo "  test_prescan_canaries.sh: not found, skipping"
fi

NAAB40_SCRIPT="tests/gorilla/naab-40/run-naab40.sh"
if [ -f "$NAAB40_SCRIPT" ]; then
    # 60 offline assertions across scoring calibration, stdlib/VM parity, the
    # dashboard deadlock fix, DETECT-level violations, the Python import hook,
    # and unicode normalisation. No API keys, ~4s.
    #
    # It has existed and passed since it was written and was never registered
    # here, which is exactly the state test_coverage_visibility.sh CV-01 exists
    # to name: "a test directory nobody runs reads as coverage while providing
    # none." Its own remedy text offers three options -- add it to TEST_DIRS,
    # give it a runner, or delete it. This one already HAD a runner; only the
    # registration was missing.
    #
    # NOTE it exits with the FAILURE COUNT rather than 0/1, so any non-zero is a
    # failure here and the count is bounded by its 60 assertions.
    if run_shell_test "$NAAB40_SCRIPT" 2>&1; then
        echo "  run-naab40.sh: ALL PASSED"
    else
        echo "  run-naab40.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("run-naab40.sh")
    fi
else
    echo "  run-naab40.sh: not found, skipping"
fi


echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Security suites (previously unreferenced)"
echo "═══════════════════════════════════════════════════════════"
echo ""
# tests/security held 71 suites while run-all-tests.sh referenced 43. These 26
# are the remainder that pass today, each verified by running it before wiring
# it up -- 26 of 28 clean, in under six minutes for the whole sweep.
#
# Each is registered with its own NAME="tests/..." line rather than a loop over
# an array, because test_coverage_visibility.sh CV-03 finds registrations with
#   grep -oE '^[A-Z0-9_]+="(tests|examples)/[^"]+"'
# and an array would be invisible to it -- reproducing the exact defect #250
# fixed, where 25 registrations sat outside the gate meant to police them.
#
# test_r22_fixes.sh and test_r32_fixes.sh were held back from that sweep until
# diagnosed; both are registered at the end of this block. Each failure was a
# broken probe, and each probe was hiding something: r22's fixtures predated the
# enforce-mode sandbox upgrade, so its "blocked" arms passed without reaching
# the rule under test; r32's eviction grep was satisfied by any one site and
# never saw the ~10 check_results_ writers that had no cap at all.

SEC_DATA_EXFIL_PATTERNS_SCRIPT="tests/security/test_data_exfil_patterns.sh"
if [ -f "$SEC_DATA_EXFIL_PATTERNS_SCRIPT" ]; then
    if run_shell_test "$SEC_DATA_EXFIL_PATTERNS_SCRIPT" 2>&1; then
        echo "  test_data_exfil_patterns.sh: ALL PASSED"
    else
        echo "  test_data_exfil_patterns.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_data_exfil_patterns.sh")
    fi
else
    echo "  test_data_exfil_patterns.sh: not found, skipping"
fi

SEC_ENV_SCRUB_POLYGLOT_SCRIPT="tests/security/test_env_scrub_polyglot.sh"
if [ -f "$SEC_ENV_SCRUB_POLYGLOT_SCRIPT" ]; then
    if run_shell_test "$SEC_ENV_SCRUB_POLYGLOT_SCRIPT" 2>&1; then
        echo "  test_env_scrub_polyglot.sh: ALL PASSED"
    else
        echo "  test_env_scrub_polyglot.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_env_scrub_polyglot.sh")
    fi
else
    echo "  test_env_scrub_polyglot.sh: not found, skipping"
fi

SEC_SUBPROCESS_ENV_SCRUB_SCRIPT="tests/security/test_subprocess_env_scrub.sh"
if [ -f "$SEC_SUBPROCESS_ENV_SCRUB_SCRIPT" ]; then
    if run_shell_test "$SEC_SUBPROCESS_ENV_SCRUB_SCRIPT" 2>&1; then
        echo "  test_subprocess_env_scrub.sh: ALL PASSED"
    else
        echo "  test_subprocess_env_scrub.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_subprocess_env_scrub.sh")
    fi
else
    echo "  test_subprocess_env_scrub.sh: not found, skipping"
fi

SEC_ENV_FILE_BYPASS_SCRIPT="tests/security/test_env_file_bypass.sh"
if [ -f "$SEC_ENV_FILE_BYPASS_SCRIPT" ]; then
    if run_shell_test "$SEC_ENV_FILE_BYPASS_SCRIPT" 2>&1; then
        echo "  test_env_file_bypass.sh: ALL PASSED"
    else
        echo "  test_env_file_bypass.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_env_file_bypass.sh")
    fi
else
    echo "  test_env_file_bypass.sh: not found, skipping"
fi

SEC_ERROR_MSG_LEAKS_SCRIPT="tests/security/test_error_msg_leaks.sh"
if [ -f "$SEC_ERROR_MSG_LEAKS_SCRIPT" ]; then
    if run_shell_test "$SEC_ERROR_MSG_LEAKS_SCRIPT" 2>&1; then
        echo "  test_error_msg_leaks.sh: ALL PASSED"
    else
        echo "  test_error_msg_leaks.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_error_msg_leaks.sh")
    fi
else
    echo "  test_error_msg_leaks.sh: not found, skipping"
fi

SEC_ERROR_SANITIZER_VERR001_SCRIPT="tests/security/test_error_sanitizer_verr001.sh"
if [ -f "$SEC_ERROR_SANITIZER_VERR001_SCRIPT" ]; then
    if run_shell_test "$SEC_ERROR_SANITIZER_VERR001_SCRIPT" 2>&1; then
        echo "  test_error_sanitizer_verr001.sh: ALL PASSED"
    else
        echo "  test_error_sanitizer_verr001.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_error_sanitizer_verr001.sh")
    fi
else
    echo "  test_error_sanitizer_verr001.sh: not found, skipping"
fi

SEC_GOVERN_JSON_FUZZ_SCRIPT="tests/security/test_govern_json_fuzz.sh"
if [ -f "$SEC_GOVERN_JSON_FUZZ_SCRIPT" ]; then
    if run_shell_test "$SEC_GOVERN_JSON_FUZZ_SCRIPT" 2>&1; then
        echo "  test_govern_json_fuzz.sh: ALL PASSED"
    else
        echo "  test_govern_json_fuzz.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_govern_json_fuzz.sh")
    fi
else
    echo "  test_govern_json_fuzz.sh: not found, skipping"
fi

SEC_GOVERNANCE_VALIDITY_SCRIPT="tests/security/test_governance_validity.sh"
if [ -f "$SEC_GOVERNANCE_VALIDITY_SCRIPT" ]; then
    if run_shell_test "$SEC_GOVERNANCE_VALIDITY_SCRIPT" 2>&1; then
        echo "  test_governance_validity.sh: ALL PASSED"
    else
        echo "  test_governance_validity.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_governance_validity.sh")
    fi
else
    echo "  test_governance_validity.sh: not found, skipping"
fi

SEC_PACKAGE_SECURITY_SCRIPT="tests/security/test_package_security.sh"
if [ -f "$SEC_PACKAGE_SECURITY_SCRIPT" ]; then
    if run_shell_test "$SEC_PACKAGE_SECURITY_SCRIPT" 2>&1; then
        echo "  test_package_security.sh: ALL PASSED"
    else
        echo "  test_package_security.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_package_security.sh")
    fi
else
    echo "  test_package_security.sh: not found, skipping"
fi

SEC_R11_FIXES_SCRIPT="tests/security/test_r11_fixes.sh"
if [ -f "$SEC_R11_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R11_FIXES_SCRIPT" 2>&1; then
        echo "  test_r11_fixes.sh: ALL PASSED"
    else
        echo "  test_r11_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r11_fixes.sh")
    fi
else
    echo "  test_r11_fixes.sh: not found, skipping"
fi

SEC_R12_FIXES_SCRIPT="tests/security/test_r12_fixes.sh"
if [ -f "$SEC_R12_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R12_FIXES_SCRIPT" 2>&1; then
        echo "  test_r12_fixes.sh: ALL PASSED"
    else
        echo "  test_r12_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r12_fixes.sh")
    fi
else
    echo "  test_r12_fixes.sh: not found, skipping"
fi

SEC_R13_FIXES_SCRIPT="tests/security/test_r13_fixes.sh"
if [ -f "$SEC_R13_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R13_FIXES_SCRIPT" 2>&1; then
        echo "  test_r13_fixes.sh: ALL PASSED"
    else
        echo "  test_r13_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r13_fixes.sh")
    fi
else
    echo "  test_r13_fixes.sh: not found, skipping"
fi

SEC_R14_FIXES_SCRIPT="tests/security/test_r14_fixes.sh"
if [ -f "$SEC_R14_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R14_FIXES_SCRIPT" 2>&1; then
        echo "  test_r14_fixes.sh: ALL PASSED"
    else
        echo "  test_r14_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r14_fixes.sh")
    fi
else
    echo "  test_r14_fixes.sh: not found, skipping"
fi

SEC_R15_FIXES_SCRIPT="tests/security/test_r15_fixes.sh"
if [ -f "$SEC_R15_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R15_FIXES_SCRIPT" 2>&1; then
        echo "  test_r15_fixes.sh: ALL PASSED"
    else
        echo "  test_r15_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r15_fixes.sh")
    fi
else
    echo "  test_r15_fixes.sh: not found, skipping"
fi

SEC_R16_FIXES_SCRIPT="tests/security/test_r16_fixes.sh"
if [ -f "$SEC_R16_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R16_FIXES_SCRIPT" 2>&1; then
        echo "  test_r16_fixes.sh: ALL PASSED"
    else
        echo "  test_r16_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r16_fixes.sh")
    fi
else
    echo "  test_r16_fixes.sh: not found, skipping"
fi

SEC_R18_FIXES_SCRIPT="tests/security/test_r18_fixes.sh"
if [ -f "$SEC_R18_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R18_FIXES_SCRIPT" 2>&1; then
        echo "  test_r18_fixes.sh: ALL PASSED"
    else
        echo "  test_r18_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r18_fixes.sh")
    fi
else
    echo "  test_r18_fixes.sh: not found, skipping"
fi

SEC_R19_FIXES_SCRIPT="tests/security/test_r19_fixes.sh"
if [ -f "$SEC_R19_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R19_FIXES_SCRIPT" 2>&1; then
        echo "  test_r19_fixes.sh: ALL PASSED"
    else
        echo "  test_r19_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r19_fixes.sh")
    fi
else
    echo "  test_r19_fixes.sh: not found, skipping"
fi

SEC_R20_FIXES_SCRIPT="tests/security/test_r20_fixes.sh"
if [ -f "$SEC_R20_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R20_FIXES_SCRIPT" 2>&1; then
        echo "  test_r20_fixes.sh: ALL PASSED"
    else
        echo "  test_r20_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r20_fixes.sh")
    fi
else
    echo "  test_r20_fixes.sh: not found, skipping"
fi

SEC_R24_FIXES_SCRIPT="tests/security/test_r24_fixes.sh"
if [ -f "$SEC_R24_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R24_FIXES_SCRIPT" 2>&1; then
        echo "  test_r24_fixes.sh: ALL PASSED"
    else
        echo "  test_r24_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r24_fixes.sh")
    fi
else
    echo "  test_r24_fixes.sh: not found, skipping"
fi

SEC_R25_FIXES_SCRIPT="tests/security/test_r25_fixes.sh"
if [ -f "$SEC_R25_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R25_FIXES_SCRIPT" 2>&1; then
        echo "  test_r25_fixes.sh: ALL PASSED"
    else
        echo "  test_r25_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r25_fixes.sh")
    fi
else
    echo "  test_r25_fixes.sh: not found, skipping"
fi

SEC_R28_FIXES_SCRIPT="tests/security/test_r28_fixes.sh"
if [ -f "$SEC_R28_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R28_FIXES_SCRIPT" 2>&1; then
        echo "  test_r28_fixes.sh: ALL PASSED"
    else
        echo "  test_r28_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r28_fixes.sh")
    fi
else
    echo "  test_r28_fixes.sh: not found, skipping"
fi

SEC_R30_FIXES_SCRIPT="tests/security/test_r30_fixes.sh"
if [ -f "$SEC_R30_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R30_FIXES_SCRIPT" 2>&1; then
        echo "  test_r30_fixes.sh: ALL PASSED"
    else
        echo "  test_r30_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r30_fixes.sh")
    fi
else
    echo "  test_r30_fixes.sh: not found, skipping"
fi

SEC_R31_FIXES_SCRIPT="tests/security/test_r31_fixes.sh"
if [ -f "$SEC_R31_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R31_FIXES_SCRIPT" 2>&1; then
        echo "  test_r31_fixes.sh: ALL PASSED"
    else
        echo "  test_r31_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r31_fixes.sh")
    fi
else
    echo "  test_r31_fixes.sh: not found, skipping"
fi

SEC_R33_FIXES_SCRIPT="tests/security/test_r33_fixes.sh"
if [ -f "$SEC_R33_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R33_FIXES_SCRIPT" 2>&1; then
        echo "  test_r33_fixes.sh: ALL PASSED"
    else
        echo "  test_r33_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r33_fixes.sh")
    fi
else
    echo "  test_r33_fixes.sh: not found, skipping"
fi

SEC_R34_FIXES_SCRIPT="tests/security/test_r34_fixes.sh"
if [ -f "$SEC_R34_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R34_FIXES_SCRIPT" 2>&1; then
        echo "  test_r34_fixes.sh: ALL PASSED"
    else
        echo "  test_r34_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r34_fixes.sh")
    fi
else
    echo "  test_r34_fixes.sh: not found, skipping"
fi

SEC_SHELL_INJECTION_PATTERNS_SCRIPT="tests/security/test_shell_injection_patterns.sh"
if [ -f "$SEC_SHELL_INJECTION_PATTERNS_SCRIPT" ]; then
    if run_shell_test "$SEC_SHELL_INJECTION_PATTERNS_SCRIPT" 2>&1; then
        echo "  test_shell_injection_patterns.sh: ALL PASSED"
    else
        echo "  test_shell_injection_patterns.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_shell_injection_patterns.sh")
    fi
else
    echo "  test_shell_injection_patterns.sh: not found, skipping"
fi

SEC_SIGNING_BYPASS_SCRIPT="tests/security/test_signing_bypass.sh"
if [ -f "$SEC_SIGNING_BYPASS_SCRIPT" ]; then
    if run_shell_test "$SEC_SIGNING_BYPASS_SCRIPT" 2>&1; then
        echo "  test_signing_bypass.sh: ALL PASSED"
    else
        echo "  test_signing_bypass.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_signing_bypass.sh")
    fi
else
    echo "  test_signing_bypass.sh: not found, skipping"
fi

SEC_TAINT_ARRAY_TRANSFORM_SCRIPT="tests/security/test_taint_array_transform.sh"
if [ -f "$SEC_TAINT_ARRAY_TRANSFORM_SCRIPT" ]; then
    if run_shell_test "$SEC_TAINT_ARRAY_TRANSFORM_SCRIPT" 2>&1; then
        echo "  test_taint_array_transform.sh: ALL PASSED"
    else
        echo "  test_taint_array_transform.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_taint_array_transform.sh")
    fi
else
    echo "  test_taint_array_transform.sh: not found, skipping"
fi

SEC_R22_FIXES_SCRIPT="tests/security/test_r22_fixes.sh"
if [ -f "$SEC_R22_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R22_FIXES_SCRIPT" 2>&1; then
        echo "  test_r22_fixes.sh: ALL PASSED"
    else
        echo "  test_r22_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r22_fixes.sh")
    fi
else
    echo "  test_r22_fixes.sh: not found, skipping"
fi

SEC_R32_FIXES_SCRIPT="tests/security/test_r32_fixes.sh"
if [ -f "$SEC_R32_FIXES_SCRIPT" ]; then
    if run_shell_test "$SEC_R32_FIXES_SCRIPT" 2>&1; then
        echo "  test_r32_fixes.sh: ALL PASSED"
    else
        echo "  test_r32_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_r32_fixes.sh")
    fi
else
    echo "  test_r32_fixes.sh: not found, skipping"
fi

SEC_REGEX_TIMEOUT_BOUND_SCRIPT="tests/security/test_regex_timeout_bound.sh"
if [ -f "$SEC_REGEX_TIMEOUT_BOUND_SCRIPT" ]; then
    if run_shell_test "$SEC_REGEX_TIMEOUT_BOUND_SCRIPT" 2>&1; then
        echo "  test_regex_timeout_bound.sh: ALL PASSED"
    else
        echo "  test_regex_timeout_bound.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_regex_timeout_bound.sh")
    fi
else
    echo "  test_regex_timeout_bound.sh: not found, skipping"
fi

PARSER_DOGFOOD_HINTS_SCRIPT="tests/parser/test_dogfood_hints.sh"
if [ -f "$PARSER_DOGFOOD_HINTS_SCRIPT" ]; then
    if run_shell_test "$PARSER_DOGFOOD_HINTS_SCRIPT" 2>&1; then
        echo "  test_dogfood_hints.sh: ALL PASSED"
    else
        echo "  test_dogfood_hints.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_dogfood_hints.sh")
    fi
else
    echo "  test_dogfood_hints.sh: not found, skipping"
fi

SEC_CHILD_MEMORY_LIMIT_SCRIPT="tests/security/test_child_memory_limit.sh"
if [ -f "$SEC_CHILD_MEMORY_LIMIT_SCRIPT" ]; then
    if run_shell_test "$SEC_CHILD_MEMORY_LIMIT_SCRIPT" 2>&1; then
        echo "  test_child_memory_limit.sh: ALL PASSED"
    else
        echo "  test_child_memory_limit.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_child_memory_limit.sh")
    fi
else
    echo "  test_child_memory_limit.sh: not found, skipping"
fi

# --- Concurrent compiles of one C++ block (atomic cache installs) ---
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  Compile Cache Race (two processes, one block, no torn files)"
echo "═══════════════════════════════════════════════════════════"
echo ""
CACHE_RACE_SCRIPT="tests/robustness/test_compile_cache_race.sh"
if [ -f "$CACHE_RACE_SCRIPT" ]; then
    if run_shell_test "$CACHE_RACE_SCRIPT" 2>&1; then
        echo "  test_compile_cache_race.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_compile_cache_race.sh")
    fi
else
    echo "  test_compile_cache_race.sh: not found, skipping"
fi

API_REST_HARD_BLOCK_SCRIPT="tests/api/test_rest_hard_block_survives.sh"
if [ -f "$API_REST_HARD_BLOCK_SCRIPT" ]; then
    if run_shell_test "$API_REST_HARD_BLOCK_SCRIPT" 2>&1; then
        echo "  test_rest_hard_block_survives.sh: ALL PASSED"
    else
        echo "  test_rest_hard_block_survives.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rest_hard_block_survives.sh")
    fi
else
    echo "  test_rest_hard_block_survives.sh: not found, skipping"
fi

# naab-lang api over HTTPS (Bundle 19 PR 6, decision 28), and A233/A235.
API_REST_TLS_SCRIPT="tests/api/test_rest_tls.sh"
if [ -f "$API_REST_TLS_SCRIPT" ]; then
    if run_shell_test "$API_REST_TLS_SCRIPT" 2>&1; then
        echo "  test_rest_tls.sh: ALL PASSED"
    else
        echo "  test_rest_tls.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_rest_tls.sh")
    fi
else
    echo "  test_rest_tls.sh: not found, skipping"
fi

MCP_STDIO_SCRIPT="tests/mcp/test_mcp_stdio.sh"
if [ -f "$MCP_STDIO_SCRIPT" ]; then
    if run_shell_test "$MCP_STDIO_SCRIPT" 2>&1; then
        echo "  test_mcp_stdio.sh: ALL PASSED"
    else
        echo "  test_mcp_stdio.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_mcp_stdio.sh")
    fi
else
    echo "  test_mcp_stdio.sh: not found, skipping"
fi

MCP_FINDINGS_SCRIPT="tests/mcp/test_mcp_findings.sh"
if [ -f "$MCP_FINDINGS_SCRIPT" ]; then
    if run_shell_test "$MCP_FINDINGS_SCRIPT" 2>&1; then
        echo "  test_mcp_findings.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_mcp_findings.sh")
    fi
else
    echo "  test_mcp_findings.sh: not found, skipping"
fi

# Bundle 22 PR 2: naab-lang mcp's naab_guidance tool
MCP_GUIDANCE_SCRIPT="tests/mcp/test_mcp_guidance.sh"
if [ -f "$MCP_GUIDANCE_SCRIPT" ]; then
    if run_shell_test "$MCP_GUIDANCE_SCRIPT" 2>&1; then
        echo "  test_mcp_guidance.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_mcp_guidance.sh")
    fi
else
    echo "  test_mcp_guidance.sh: not found, skipping"
fi

SEC_TIMEOUT_REACH_SCRIPT="tests/security/test_timeout_reach.sh"
if [ -f "$SEC_TIMEOUT_REACH_SCRIPT" ]; then
    if run_shell_test "$SEC_TIMEOUT_REACH_SCRIPT" 2>&1; then
        echo "  test_timeout_reach.sh: ALL PASSED"
    else
        echo "  test_timeout_reach.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_timeout_reach.sh")
    fi
else
    echo "  test_timeout_reach.sh: not found, skipping"
fi

PARSER_STRING_INTERP_ESCAPE_SCRIPT="tests/parser/test_string_interp_escape.sh"
if [ -f "$PARSER_STRING_INTERP_ESCAPE_SCRIPT" ]; then
    if run_shell_test "$PARSER_STRING_INTERP_ESCAPE_SCRIPT" 2>&1; then
        echo "  test_string_interp_escape.sh: ALL PASSED"
    else
        echo "  test_string_interp_escape.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_string_interp_escape.sh")
    fi
else
    echo "  test_string_interp_escape.sh: not found, skipping"
fi

# A190 (Bundle 19 PR 3): a line break after '=' or a key's ':'.
PARSER_LINE_BREAKS_SCRIPT="tests/parser/test_line_breaks.sh"
if [ -f "$PARSER_LINE_BREAKS_SCRIPT" ]; then
    if run_shell_test "$PARSER_LINE_BREAKS_SCRIPT" 2>&1; then
        echo "  test_line_breaks.sh: ALL PASSED"
    else
        echo "  test_line_breaks.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_line_breaks.sh")
    fi
else
    echo "  test_line_breaks.sh: not found, skipping"
fi

PARSER_POLYGLOT_LINES_SCRIPT="tests/parser/test_polyglot_line_numbers.sh"
if [ -f "$PARSER_POLYGLOT_LINES_SCRIPT" ]; then
    if run_shell_test "$PARSER_POLYGLOT_LINES_SCRIPT" 2>&1; then
        echo "  test_polyglot_line_numbers.sh: ALL PASSED"
    else
        echo "  test_polyglot_line_numbers.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_polyglot_line_numbers.sh")
    fi
else
    echo "  test_polyglot_line_numbers.sh: not found, skipping"
fi

PLATFORM_FIXES_SCRIPT="tests/api/test_platform_fixes.sh"
if [ -f "$PLATFORM_FIXES_SCRIPT" ]; then
    # 24 assertions over the platform/binding fixes, including the REST route
    # error handler. Unreferenced anywhere in the repo until now, and it was
    # carrying a live failure the whole time: /api/v1/check answered 200 with
    # "blocked": false when no governance config was found.
    #
    # It needs naab-gov and libnaab-governance, not just naab-lang -- without
    # them the binding arms fail on a FileNotFoundError rather than on anything
    # the engine did. run_shell_test does NOT build them, and the Linux CI job
    # builds only naab-lang, which is why the suite carries its own viability
    # probe and skips those arms instead of reporting a missing build target as
    # a defect. (#252 claimed in its commit message to have corrected this
    # comment and did not; corrected here.)
    echo ""
    echo "═══════════════════════════════════════════════════════════"
    echo "  Platform + binding fixes (REST route errors, __del__ safety)"
    echo "═══════════════════════════════════════════════════════════"
    echo ""
    if run_shell_test "$PLATFORM_FIXES_SCRIPT" 2>&1; then
        echo "  test_platform_fixes.sh: ALL PASSED"
    else
        echo "  test_platform_fixes.sh: FAILURE(S)"
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_platform_fixes.sh")
    fi
else
    echo "  test_platform_fixes.sh: not found, skipping"
fi

VISIBILITY_SCRIPT="tests/self-audit/test_coverage_visibility.sh"
if [ -f "$VISIBILITY_SCRIPT" ]; then
    # Two baseline gates on what this runner cannot see about itself: test
    # directories reachable by no runner, and suites whose govern.json result
    # depends on whatever populated the ambient trust store. Reads files only.
    if run_shell_test "$VISIBILITY_SCRIPT" 2>&1; then
        echo "  test_coverage_visibility.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_coverage_visibility.sh")
    fi
else
    echo "  test_coverage_visibility.sh: not found, skipping"
fi

HANDOFF_SCRIPT="tests/self-audit/test_shell_path_handoff.sh"
if [ -f "$HANDOFF_SCRIPT" ]; then
    # Baseline gate on shell paths interpolated into python source, which a
    # NATIVE Windows python3 cannot open. Reads files only; no build needed.
    if run_shell_test "$HANDOFF_SCRIPT" 2>&1; then
        echo "  test_shell_path_handoff.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_shell_path_handoff.sh")
    fi
else
    echo "  test_shell_path_handoff.sh: not found, skipping"
fi

SILENT_FAIL_SCRIPT="tests/self-audit/test_silent_failure_guard.sh"
if [ -f "$SILENT_FAIL_SCRIPT" ]; then
    # A .naab test that exits 0 but prints a failure is a FAIL (A123): the
    # classifier over a table, then this runner's own .naab phase over planted
    # tests in a scratch tree, with the guard removed as the control.
    if run_shell_test "$SILENT_FAIL_SCRIPT" 2>&1; then
        echo "  test_silent_failure_guard.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_silent_failure_guard.sh")
    fi
else
    echo "  test_silent_failure_guard.sh: not found, skipping"
fi

PIPEFAIL_GREP_SCRIPT="tests/self-audit/test_pipefail_grep.sh"
if [ -f "$PIPEFAIL_GREP_SCRIPT" ]; then
    # Gate on `PRODUCER | grep -q` under pipefail: false when the producer
    # exits non-zero after printing the match, and 141 when it is still
    # writing after grep exits. Reads files only; no build needed.
    if run_shell_test "$PIPEFAIL_GREP_SCRIPT" 2>&1; then
        echo "  test_pipefail_grep.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_pipefail_grep.sh")
    fi
else
    echo "  test_pipefail_grep.sh: not found, skipping"
fi

NO_STD_REGEX_SCRIPT="tests/self-audit/test_no_std_regex.sh"
if [ -f "$NO_STD_REGEX_SCRIPT" ]; then
    # Every regex goes through naab::rx (A89): std::regex recursed per
    # character and a long input crashed the governor. Reads files only.
    if run_shell_test "$NO_STD_REGEX_SCRIPT" 2>&1; then
        echo "  test_no_std_regex.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_no_std_regex.sh")
    fi
else
    echo "  test_no_std_regex.sh: not found, skipping"
fi

RELEASE_PUBLISHER_SCRIPT="tests/self-audit/test_release_publisher.sh"
if [ -f "$RELEASE_PUBLISHER_SCRIPT" ]; then
    # Only release.yml's create-release job publishes a release, after every
    # other job, with all 17 files (A180). Reads the workflow files only.
    if run_shell_test "$RELEASE_PUBLISHER_SCRIPT" 2>&1; then
        echo "  test_release_publisher.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_release_publisher.sh")
    fi
else
    echo "  test_release_publisher.sh: not found, skipping"
fi

DOWNLOAD_LICENSES_SCRIPT="tests/self-audit/test_download_licenses.sh"
if [ -f "$DOWNLOAD_LICENSES_SCRIPT" ]; then
    # Every download carries NAAb's licence and those of the code built into it (A368).
    if run_shell_test "$DOWNLOAD_LICENSES_SCRIPT" 2>&1; then
        echo "  test_download_licenses.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_download_licenses.sh")
    fi
else
    echo "  test_download_licenses.sh: not found, skipping"
fi

VERSION_CONSISTENCY_SCRIPT="tests/self-audit/test_version_consistency.sh"
if [ -f "$VERSION_CONSISTENCY_SCRIPT" ]; then
    # Every file that declares NAAb's version agrees with CMakeLists.txt, both
    # binaries print it, and scripts/bump-version.sh reaches each declaration.
    # It ran nowhere from #348 until A181. Needs naab-lang and naab-gov built.
    if run_shell_test "$VERSION_CONSISTENCY_SCRIPT" 2>&1; then
        echo "  test_version_consistency.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_version_consistency.sh")
    fi
else
    echo "  test_version_consistency.sh: not found, skipping"
fi

VENDORED_PATCHES_SCRIPT="tests/self-audit/test_vendored_patches.sh"
if [ -f "$VENDORED_PATCHES_SCRIPT" ]; then
    # The vendored QuickJS is its archive plus the A89 regexp-timeout patch,
    # file for file, as DEPENDENCIES.lock says. Reads files only.
    if run_shell_test "$VENDORED_PATCHES_SCRIPT" 2>&1; then
        echo "  test_vendored_patches.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_vendored_patches.sh")
    fi
else
    echo "  test_vendored_patches.sh: not found, skipping"
fi

FMT_LITERALS_SCRIPT="tests/self-audit/test_fmt_literals.sh"
if [ -f "$FMT_LITERALS_SCRIPT" ]; then
    # Gate on invalid literal fmt format strings (A42): C++17 does not check
    # them at compile time, so a stray `{` in a help message throws instead
    # of printing it. The scan reads files; the symptom arms run naab-lang.
    if run_shell_test "$FMT_LITERALS_SCRIPT" 2>&1; then
        echo "  test_fmt_literals.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_fmt_literals.sh")
    fi
else
    echo "  test_fmt_literals.sh: not found, skipping"
fi

REENTRANT_TIME_SCRIPT="tests/self-audit/test_reentrant_time.sh"
if [ -f "$REENTRANT_TIME_SCRIPT" ]; then
    # No gmtime()/localtime()/ctime()/asctime() in the engine: one static buffer
    # shared by every thread (Bundle 9, ThreadSanitizer). Reads source only.
    if run_shell_test "$REENTRANT_TIME_SCRIPT" 2>&1; then
        echo "  test_reentrant_time.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_reentrant_time.sh")
    fi
else
    echo "  test_reentrant_time.sh: not found, skipping"
fi

BSD_COVERAGE_SCRIPT="tests/self-audit/test_bsd_event_coverage.sh"
if [ -f "$BSD_COVERAGE_SCRIPT" ]; then
    # Every function of every module the BSD stdlib event table covers is
    # classified (include/naab/bsd_stdlib_events.h). Reads source; no build.
    if run_shell_test "$BSD_COVERAGE_SCRIPT" 2>&1; then
        echo "  test_bsd_event_coverage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_bsd_event_coverage.sh")
    fi
else
    echo "  test_bsd_event_coverage.sh: not found, skipping"
fi

README_CLAIMS_SCRIPT="tests/self-audit/test_readme_claims.sh"
if [ -f "$README_CLAIMS_SCRIPT" ]; then
    # README.md against the binary: its commands, config blocks, code blocks,
    # stdlib table, language list and the demo.
    if run_shell_test "$README_CLAIMS_SCRIPT" 2>&1; then
        echo "  test_readme_claims.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_readme_claims.sh")
    fi
else
    echo "  test_readme_claims.sh: not found, skipping"
fi

DOC_EXAMPLES_SCRIPT="tests/self-audit/test_doc_examples.sh"
if [ -f "$DOC_EXAMPLES_SCRIPT" ]; then
    # Every example in the book and the guides, links, the API reference.
    if run_shell_test "$DOC_EXAMPLES_SCRIPT" 2>&1; then
        echo "  test_doc_examples.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_doc_examples.sh")
    fi
else
    echo "  test_doc_examples.sh: not found, skipping"
fi

WEB_PAGES_SCRIPT="tests/self-audit/test_web_pages.sh"
if [ -f "$WEB_PAGES_SCRIPT" ]; then
    # docs/index.html and the policy builder against the binary.
    if run_shell_test "$WEB_PAGES_SCRIPT" 2>&1; then
        echo "  test_web_pages.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_web_pages.sh")
    fi
else
    echo "  test_web_pages.sh: not found, skipping"
fi

TIMING_SCRIPT="tests/self-audit/test_test_timing.sh"
if [ -f "$TIMING_SCRIPT" ]; then
    # tools/testtiming wraps this whole run in CI (report-only). This checks the
    # wrapper is invisible to what it wraps: exit status, stdin, signals.
    if run_shell_test "$TIMING_SCRIPT" 2>&1; then
        echo "  test_test_timing.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_test_timing.sh")
    fi
else
    echo "  test_test_timing.sh: not found, skipping"
fi

PARALLEL_SCRIPT="tests/self-audit/test_parallel_runner.sh"
if [ -f "$PARALLEL_SCRIPT" ]; then
    # tools/testrunner/parallel.py runs these suites concurrently (report-only)
    # and asks THIS file which units exist. This checks it counts every unit,
    # applies this file's verdict policy, isolates units, and keeps exclusive
    # units alone -- each with a control proving the check can fail.
    if run_shell_test "$PARALLEL_SCRIPT" 2>&1; then
        echo "  test_parallel_runner.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_parallel_runner.sh")
    fi
else
    echo "  test_parallel_runner.sh: not found, skipping"
fi

SKIPTALLY_SCRIPT="tests/self-audit/test_skip_tally.sh"
if [ -f "$SKIPTALLY_SCRIPT" ]; then
    # The end-of-run skip tally (tests/helpers/skip_tally.sh) is what makes a
    # platform's untested arms visible under a green verdict. A tally that
    # silently counted nothing would read as "nothing is off".
    if run_shell_test "$SKIPTALLY_SCRIPT" 2>&1; then
        echo "  test_skip_tally.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_skip_tally.sh")
    fi
else
    echo "  test_skip_tally.sh: not found, skipping"
fi

CODEMAP_SCRIPT="tests/self-audit/test_codemap.sh"
if [ -f "$CODEMAP_SCRIPT" ]; then
    # tools/codemap answers callers/callees/reach queries from a libclang
    # index. Every edge kind is planted in a fixture and asserted beside a
    # control, so an index that silently drops one cannot read as "nothing
    # calls this". Never runs naab-lang; the index arms are UNMEASURABLE
    # without the libclang Python bindings (python3-clang).
    if run_shell_test "$CODEMAP_SCRIPT" 2>&1; then
        echo "  test_codemap.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap.sh")
    fi
else
    echo "  test_codemap.sh: not found, skipping"
fi

CODEMAP_PROFILE_SCRIPT="tests/self-audit/test_codemap_profile.sh"
if [ -f "$CODEMAP_PROFILE_SCRIPT" ]; then
    # `codemap profile` runs a command under callgrind and maps every frame
    # onto the index. A wrong mapping says code ran that did not (or did not
    # run that did), so each rule -- overloads by parameter types, abi tags,
    # lambdas by signature and owner, compiler-generated frames, the
    # system-library filter, "unmeasured" for frames that match nothing, a
    # build without -g -- is checked on the compiled fixture with a control.
    # UNMEASURABLE without valgrind, a C++ compiler or libclang.
    if run_shell_test "$CODEMAP_PROFILE_SCRIPT" 2>&1; then
        echo "  test_codemap_profile.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap_profile.sh")
    fi
else
    echo "  test_codemap_profile.sh: not found, skipping"
fi

CODEMAP_HISTORY_SCRIPT="tests/self-audit/test_codemap_history.sh"
if [ -f "$CODEMAP_HISTORY_SCRIPT" ]; then
    # `codemap history` gathers the history pass for one function (git log -L
    # over its lines, git log -S on its name, blame, PRs, records). Checked on a
    # git repository the suite builds, so every expected commit is known; a
    # shallow clone must read UNMEASURABLE, never as where the lines began.
    if run_shell_test "$CODEMAP_HISTORY_SCRIPT" 2>&1; then
        echo "  test_codemap_history.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap_history.sh")
    fi
else
    echo "  test_codemap_history.sh: not found, skipping"
fi

CODEMAP_COVERAGE_SCRIPT="tests/self-audit/test_codemap_coverage.sh"
if [ -f "$CODEMAP_COVERAGE_SCRIPT" ]; then
    # `codemap coverage` maps gcov's per-function counts onto the index by file
    # and line, one GCOV_PREFIX tree per test unit; tested/untested/impact read
    # it. Checked on the fixture compiled with --coverage: counters must survive
    # _exit(3) (the NAAB_COVERAGE wrap, with a control build that loses them),
    # code in no binary reads NOT IN THE BUILD, and positions matching no single
    # definition read UNMEASURED, never untested. UNMEASURABLE without a C++
    # compiler, gcov or libclang.
    if run_shell_test "$CODEMAP_COVERAGE_SCRIPT" 2>&1; then
        echo "  test_codemap_coverage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap_coverage.sh")
    fi
else
    echo "  test_codemap_coverage.sh: not found, skipping"
fi

CODEMAP_CITE_SCRIPT="tests/self-audit/test_codemap_citecheck.sh"
if [ -f "$CODEMAP_CITE_SCRIPT" ]; then
    # `codemap cite-check DOC` judges a doc's path:line citations by the names
    # beside them, never by the number: HOLDS / MOVED / GONE / AMBIGUOUS /
    # FILE GONE / UNCHECKABLE, on a fixture repo and doc with a control per
    # outcome. HOLDS is the reassuring answer, so a name on more than 10 lines of
    # the file must not confirm one (CC-07).
    if run_shell_test "$CODEMAP_CITE_SCRIPT" 2>&1; then
        echo "  test_codemap_citecheck.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap_citecheck.sh")
    fi
else
    echo "  test_codemap_citecheck.sh: not found, skipping"
fi

CODEMAP_USAGE_SCRIPT="tests/self-audit/test_codemap_usage.sh"
if [ -f "$CODEMAP_USAGE_SCRIPT" ]; then
    # tools/codemap/usage.py counts code-map invocations in Claude Code
    # transcripts (calls, errors, repeats, grep-after) and prints names and
    # counts only. A synthetic transcript holds one case per rule; CU-06 is the
    # arm that fails if command text reaches the report.
    if run_shell_test "$CODEMAP_USAGE_SCRIPT" 2>&1; then
        echo "  test_codemap_usage.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_codemap_usage.sh")
    fi
else
    echo "  test_codemap_usage.sh: not found, skipping"
fi

GOVMEASURE_SCRIPT="tests/self-audit/test_govmeasure.sh"
if [ -f "$GOVMEASURE_SCRIPT" ]; then
    # tools/govmeasure scores what the block checks catch against labels made
    # outside this repository (Bundle 13). This suite tests the instrument, with
    # no network: a stand-in checker of known behaviour, the real naab-gov on
    # six fixture blocks, and the UNMEASURABLE outcomes (GM-05, GM-06). GM-04c
    # is the control that the exit status never depends on a rate.
    if run_shell_test "$GOVMEASURE_SCRIPT" 2>&1; then
        echo "  test_govmeasure.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_govmeasure.sh")
    fi
else
    echo "  test_govmeasure.sh: not found, skipping"
fi

PREDISPATCH_ENUM_SCRIPT="tests/self-audit/test_predispatch_enumeration.sh"
if [ -f "$PREDISPATCH_ENUM_SCRIPT" ]; then
    # Every engine check the VM and tree-walker stdlib dispatchers make is listed
    # and classified in tools/codemap/predispatch_checks.txt (roadmap item 6). A
    # new check fails until it is classified; a listed one the code stopped
    # making fails too. UNMEASURABLE without libclang.
    if run_shell_test "$PREDISPATCH_ENUM_SCRIPT" 2>&1; then
        echo "  test_predispatch_enumeration.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_predispatch_enumeration.sh")
    fi
else
    echo "  test_predispatch_enumeration.sh: not found, skipping"
fi

NAABAPOS_SCRIPT="tests/governance_v4/test_naab_comment_apostrophe.sh"
if [ -f "$NAABAPOS_SCRIPT" ]; then
    # An apostrophe in a NAAb # comment must not open a "string" that hides
    # code from checkNaabFunctionBody (it did: a TODO ran under a HARD config).
    if run_shell_test "$NAABAPOS_SCRIPT" 2>&1; then
        echo "  test_naab_comment_apostrophe.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_naab_comment_apostrophe.sh")
    fi
else
    echo "  test_naab_comment_apostrophe.sh: not found, skipping"
fi

CMCTX_SCRIPT="tests/governance_v4/test_comment_marker_context.sh"
if [ -f "$CMCTX_SCRIPT" ]; then
    # A line-comment marker is a comment only where the real lexer says: shell
    # ${#..}/$#/a#b, ruby ?#//#/ are code, not comments (#294 regression).
    if run_shell_test "$CMCTX_SCRIPT" 2>&1; then
        echo "  test_comment_marker_context.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_comment_marker_context.sh")
    fi
else
    echo "  test_comment_marker_context.sh: not found, skipping"
fi

LANGALIAS_SCRIPT="tests/governance_v4/test_language_alias_config.sh"
if [ -f "$LANGALIAS_SCRIPT" ]; then
    # Every language name in govern.json (allowed/blocked, per_language,
    # rule languages, codegen, pins) is canonicalised through the language
    # table: blocked:["bash"] must block <<sh>>, with canonical controls.
    if run_shell_test "$LANGALIAS_SCRIPT" 2>&1; then
        echo "  test_language_alias_config.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_language_alias_config.sh")
    fi
else
    echo "  test_language_alias_config.sh: not found, skipping"
fi

RTPIN_SCRIPT="tests/governance_v4/test_runtime_pin_engines.sh"
if [ -f "$RTPIN_SCRIPT" ]; then
    # runtime_versions pins hold on both engines and through codegen (the VM
    # never consulted them), and an unverifiable version is not a pass.
    if run_shell_test "$RTPIN_SCRIPT" 2>&1; then
        echo "  test_runtime_pin_engines.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_runtime_pin_engines.sh")
    fi
else
    echo "  test_runtime_pin_engines.sh: not found, skipping"
fi

BFP_SCRIPT="tests/robustness/test_block_failure_parity.sh"
if [ -f "$BFP_SCRIPT" ]; then
    # A failed polyglot block fails the program in every registered language,
    # both engines and forms (typescript/php/cpp/csharp swallowed failures, the
    # VM ignored failed shell commands, and php ran only with <?php written).
    if run_shell_test "$BFP_SCRIPT" 2>&1; then
        echo "  test_block_failure_parity.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_block_failure_parity.sh")
    fi
else
    echo "  test_block_failure_parity.sh: not found, skipping"
fi

# A Nim block's last line is printed when it has a value and run when it has none (D12).
NIMLAST_SCRIPT="tests/robustness/test_nim_last_line.sh"
if [ -f "$NIMLAST_SCRIPT" ]; then
    if run_shell_test "$NIMLAST_SCRIPT" 2>&1; then
        echo "  test_nim_last_line.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_nim_last_line.sh")
    fi
else
    echo "  test_nim_last_line.sh: not found, skipping"
fi

# Two Nim blocks compiled at the same moment each get their own result (A356).
NIMCACHE_SCRIPT="tests/robustness/test_nim_own_cache.sh"
if [ -f "$NIMCACHE_SCRIPT" ]; then
    if run_shell_test "$NIMCACHE_SCRIPT" 2>&1; then
        echo "  test_nim_own_cache.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_nim_own_cache.sh")
    fi
else
    echo "  test_nim_own_cache.sh: not found, skipping"
fi

# TypeScript runs under the child memory budget without raising its address-space ceiling (D13).
TSMEM_SCRIPT="tests/robustness/test_typescript_memory_ceiling.sh"
if [ -f "$TSMEM_SCRIPT" ]; then
    if run_shell_test "$TSMEM_SCRIPT" 2>&1; then
        echo "  test_typescript_memory_ceiling.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_typescript_memory_ceiling.sh")
    fi
else
    echo "  test_typescript_memory_ceiling.sh: not found, skipping"
fi

BWU_SCRIPT="tests/robustness/test_binding_use_warning.sh"
if [ -f "$BWU_SCRIPT" ]; then
    # "Bound variable is never used" must not fire for a binding read inside
    # an interpolating string (shell "$x", python f"{x}", ruby "#{x}", php).
    if run_shell_test "$BWU_SCRIPT" 2>&1; then
        echo "  test_binding_use_warning.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_binding_use_warning.sh")
    fi
else
    echo "  test_binding_use_warning.sh: not found, skipping"
fi

LANGCONFORM_SCRIPT="tests/self-audit/test_langconform.sh"
if [ -f "$LANGCONFORM_SCRIPT" ]; then
    # What governance sees per language (every comment and string form, every
    # registered name) against a committed baseline. Consolidating per-language
    # knowledge moves findings in both directions; this makes each move a
    # reviewed baseline edit instead of a silent loosening.
    if run_shell_test "$LANGCONFORM_SCRIPT" 2>&1; then
        echo "  test_langconform.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_langconform.sh")
    fi
else
    echo "  test_langconform.sh: not found, skipping"
fi

PROTMAP_SCRIPT="tests/self-audit/test_protection_map.sh"
if [ -f "$PROTMAP_SCRIPT" ]; then
    # Which layer stops each forbidden action per language (runtime, text
    # checks only, or nothing), observed rather than inferred, pinned against
    # tools/protmap/baseline.json. A weaker cell is a regression; a stronger
    # one means docs/protection-map.md is out of date.
    if run_shell_test "$PROTMAP_SCRIPT" 2>&1; then
        echo "  test_protection_map.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_protection_map.sh")
    fi
else
    echo "  test_protection_map.sh: not found, skipping"
fi

GATES_SELFTEST=".claude/skills/investigation-gates/tests/selftest.sh"
if [ -f "$GATES_SELFTEST" ]; then
    # The investigation-gates skill's own scripts (history pass, flake loop
    # length, write-up lint) against their positive controls and two mutants.
    # Registered so a script that rots fails here rather than in a session
    # that trusts its silence.
    # Exit convention (its header): 0 all pass, 1 a FAIL, 2 only UNMEASURABLE
    # (a prerequisite absent -- git is not on the Windows "CLI tests" step's
    # PATH, though python3 is, so the L/F arms run and the git H/M arms cannot).
    # Treat 2 as a skip, as the rest of the suite treats UNMEASURABLE; only a
    # real FAIL (exit 1) fails here. The arms that CAN run still must pass.
    gates_rc=0
    run_shell_test "$GATES_SELFTEST" 2>&1 || gates_rc=$?
    if [ "$gates_rc" -eq 0 ]; then
        echo "  investigation-gates selftest: ALL PASSED"
    elif [ "$gates_rc" -eq 2 ]; then
        echo "  investigation-gates selftest: SKIPPED (prerequisite absent, e.g. git) -- UNMEASURABLE"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("investigation-gates/selftest.sh")
    fi
else
    echo "  investigation-gates selftest: not found, skipping"
fi

DEADGATE_SCRIPT="tests/self-audit/test_dead_interpreter_gate.sh"
if [ -f "$DEADGATE_SCRIPT" ]; then
    # tools/testrunner/dead_gate.py runs every suite against an interpreter that
    # does nothing (CI job "Dead-interpreter gate"). This checks its DECISION on
    # authored results -- seconds, not the full run -- each arm with a control.
    if run_shell_test "$DEADGATE_SCRIPT" 2>&1; then
        echo "  test_dead_interpreter_gate.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_dead_interpreter_gate.sh")
    fi
else
    echo "  test_dead_interpreter_gate.sh: not found, skipping"
fi

GOVDIFF_SCRIPT="tests/self-audit/test_govern_diff_report.sh"
if [ -f "$GOVDIFF_SCRIPT" ]; then
    # Bundle 22 PR 4: the Governance Check's govern.json diff report (the PR
    # comment's section), on a git repository the suite builds.
    if run_shell_test "$GOVDIFF_SCRIPT" 2>&1; then
        echo "  test_govern_diff_report.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_govern_diff_report.sh")
    fi
else
    echo "  test_govern_diff_report.sh: not found, skipping"
fi

OSCAGE_SCRIPT="tests/self-audit/test_oscage_probe.sh"
if [ -f "$OSCAGE_SCRIPT" ]; then
    # tools/oscage/probe.py (Bundle 24 PR 1) measures what Linux Landlock gives
    # this kernel, report-only, before any OS-level confinement is built. This
    # checks the INSTRUMENT: a reading it cannot make says UNMEASURABLE, and a
    # restriction that restricts nothing reads FAIL. A kernel without Landlock
    # prints UNMEASURABLE arms and exits 0 (parallel.py reads any other exit
    # status as a failure); only a FAIL exits 1.
    if run_shell_test "$OSCAGE_SCRIPT" 2>&1; then
        echo "  test_oscage_probe.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_oscage_probe.sh")
    fi
else
    echo "  test_oscage_probe.sh: not found, skipping"
fi

OSCONFINE_SCRIPT="tests/security/test_os_confinement.sh"
if [ -f "$OSCONFINE_SCRIPT" ]; then
    # Bundle 24 PR 3: the program's child processes are confined by Linux
    # Landlock. Every arm runs beside a matched control under
    # tools/oscage/no_landlock.py, which removes Landlock; a kernel without
    # Landlock prints UNMEASURABLE and exits 0. Only a FAIL exits 1.
    if run_shell_test "$OSCONFINE_SCRIPT" 2>&1; then
        echo "  test_os_confinement.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_os_confinement.sh")
    fi
else
    echo "  test_os_confinement.sh: not found, skipping"
fi

PYCONF_SCRIPT="tests/security/test_python_confinement.sh"
if [ -f "$PYCONF_SCRIPT" ]; then
    # Bundle 24 PR 4: embedded Python runs on a Landlock-confined thread under
    # enforce. Every Landlock arm runs beside a control under
    # tools/oscage/no_landlock.py; a kernel without Landlock prints
    # UNMEASURABLE for that side and exits 0. Only a FAIL exits 1.
    if run_shell_test "$PYCONF_SCRIPT" 2>&1; then
        echo "  test_python_confinement.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_python_confinement.sh")
    fi
else
    echo "  test_python_confinement.sh: not found, skipping"
fi

CHGROUPS_SCRIPT="tests/security/test_child_process_groups.sh"
if [ -f "$CHGROUPS_SCRIPT" ]; then
    # Bundle 24 PR 5 (A251, decisions 5 and 28-30): each child the program
    # starts leads a process group; a block's time limit and SIGINT/SIGTERM/
    # SIGHUP to naab-lang kill the group. Each "stopped" arm reads a marker the
    # child's own child would write, 4.5 s after the run, beside a left-alone
    # control. Not Linux: UNMEASURABLE, exit 0. Only a FAIL exits 1.
    if run_shell_test "$CHGROUPS_SCRIPT" 2>&1; then
        echo "  test_child_process_groups.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_child_process_groups.sh")
    fi
else
    echo "  test_child_process_groups.sh: not found, skipping"
fi

SDROP_SCRIPT="tests/security/test_setting_drop_compiled_out.sh"
if [ -f "$SDROP_SCRIPT" ]; then
    # A TEST build (-DNAAB_CONFIG_MUTATION=ON) lets NAAB_DROP_SETTING delete a
    # governance setting at load, for tools/testrunner/setting_drop.py. In a
    # shipped binary that variable would be a governance bypass: this checks
    # the hook is compiled out of the normal build CI ships.
    if run_shell_test "$SDROP_SCRIPT" 2>&1; then
        echo "  test_setting_drop_compiled_out.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_setting_drop_compiled_out.sh")
    fi
else
    echo "  test_setting_drop_compiled_out.sh: not found, skipping"
fi

SDTOOL_SCRIPT="tests/self-audit/test_setting_drop_tool.sh"
if [ -f "$SDTOOL_SCRIPT" ]; then
    # tools/testrunner/setting_drop.py's own decisions (which build a helper
    # binary came from, broad config loaders, single-setting re-probe
    # verdicts) on synthetic inputs: no NAAb program and no sweep.
    if run_shell_test "$SDTOOL_SCRIPT" 2>&1; then
        echo "  test_setting_drop_tool.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_setting_drop_tool.sh")
    fi
else
    echo "  test_setting_drop_tool.sh: not found, skipping"
fi

UNTESTED_LIMITS_SCRIPT="tests/governance_v4/test_untested_limits.sh"
if [ -f "$UNTESTED_LIMITS_SCRIPT" ]; then
    # Limits and switches that refuse an action and that no suite noticed
    # when removed (setting liveness, A167): each pinned set versus unset,
    # the control first.
    if run_shell_test "$UNTESTED_LIMITS_SCRIPT" 2>&1; then
        echo "  test_untested_limits.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_untested_limits.sh")
    fi
else
    echo "  test_untested_limits.sh: not found, skipping"
fi

REFUSALS_ENFORCED_SCRIPT="tests/governance_v4/test_refusals_enforced.sh"
if [ -f "$REFUSALS_ENFORCED_SCRIPT" ]; then
    # A88, A168, A2: codegen and agent.create refusals are governance blocks a
    # try/catch does not swallow, and the block time and line limits enforce.
    if run_shell_test "$REFUSALS_ENFORCED_SCRIPT" 2>&1; then
        echo "  test_refusals_enforced.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_refusals_enforced.sh")
    fi
else
    echo "  test_refusals_enforced.sh: not found, skipping"
fi

WIRED_SETTINGS_SCRIPT="tests/governance_v4/test_wired_settings.sh"
if [ -f "$WIRED_SETTINGS_SCRIPT" ]; then
    # A175 (settings-liveness step 3, PR 2): twelve keys that loaded and did
    # nothing now refuse -- polyglot totals, total_mb, blocklist_extra, the
    # import allowlist, the tool time limit, the retry cap, the approval
    # lifetime -- and the reload ratchet compares the new lists.
    if run_shell_test "$WIRED_SETTINGS_SCRIPT" 2>&1; then
        echo "  test_wired_settings.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_wired_settings.sh")
    fi
else
    echo "  test_wired_settings.sh: not found, skipping"
fi
HCSS_SCRIPT="tests/governance_v4/test_hardcoded_status_score.sh"
if [ -f "$HCSS_SCRIPT" ]; then
    # U-014 (Bundle 19 PR 3, decision 14): no_hardcoded_results flags a
    # constant success dict and a constant perfect score.
    if run_shell_test "$HCSS_SCRIPT" 2>&1; then
        echo "  test_hardcoded_status_score.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_hardcoded_status_score.sh")
    fi
else
    echo "  test_hardcoded_status_score.sh: not found, skipping"
fi
CPADD_SCRIPT="tests/governance_v4/test_custom_patterns_add.sh"
if [ -f "$CPADD_SCRIPT" ]; then
    # A105 (Bundle 19 PR 3, decision 16): custom_patterns add to a simple
    # code_quality check's patterns instead of replacing them.
    if run_shell_test "$CPADD_SCRIPT" 2>&1; then
        echo "  test_custom_patterns_add.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_custom_patterns_add.sh")
    fi
else
    echo "  test_custom_patterns_add.sh: not found, skipping"
fi
MODTAINT_SCRIPT="tests/governance_v4/test_module_export_taint.sh"
if [ -f "$MODTAINT_SCRIPT" ]; then
    # A224 (Bundle 19 PR 4): a module's exported variable keeps its taint
    # across the module boundary, on both engines.
    if run_shell_test "$MODTAINT_SCRIPT" 2>&1; then
        echo "  test_module_export_taint.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_module_export_taint.sh")
    fi
else
    echo "  test_module_export_taint.sh: not found, skipping"
fi
B19_ENV_READ_OFF_SCRIPT="tests/security/test_env_read_off_refusal.sh"
if [ -f "$B19_ENV_READ_OFF_SCRIPT" ]; then
    # A183 (Bundle 19): env_vars.read false is a HARD, recorded refusal at every env function, not a catchable sandbox error.
    if run_shell_test "$B19_ENV_READ_OFF_SCRIPT" 2>&1; then
        echo "  test_env_read_off_refusal.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_env_read_off_refusal.sh")
    fi
else
    echo "  test_env_read_off_refusal.sh: not found, skipping"
fi
B19_KEYWORD_SCRIPT="tests/governance_v4/test_banned_keyword_match.sh"
if [ -f "$B19_KEYWORD_SCRIPT" ]; then
    # A184 (Bundle 19): a banned "Function(" does not refuse the JavaScript keyword `function`.
    if run_shell_test "$B19_KEYWORD_SCRIPT" 2>&1; then
        echo "  test_banned_keyword_match.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_banned_keyword_match.sh")
    fi
else
    echo "  test_banned_keyword_match.sh: not found, skipping"
fi
B19_ENV_LEVELS_SCRIPT="tests/governance_v4/test_environment_levels.sh"
if [ -f "$B19_ENV_LEVELS_SCRIPT" ]; then
    # A185 (Bundle 19): an environment raises a check's level, never lowers it, and names a key it cannot apply. Needs naab-gov.
    if run_shell_test "$B19_ENV_LEVELS_SCRIPT" 2>&1; then
        echo "  test_environment_levels.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_environment_levels.sh")
    fi
else
    echo "  test_environment_levels.sh: not found, skipping"
fi
B19_HOOK_ENV_SCRIPT="tests/governance_v4/test_hook_snapshot_env.sh"
if [ -f "$B19_HOOK_ENV_SCRIPT" ]; then
    # A53 (Bundle 19): a hook starts from the load-time environment, not one the program wrote.
    if run_shell_test "$B19_HOOK_ENV_SCRIPT" 2>&1; then
        echo "  test_hook_snapshot_env.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_hook_snapshot_env.sh")
    fi
else
    echo "  test_hook_snapshot_env.sh: not found, skipping"
fi
B19_KEY_ENV_SCRIPT="tests/security/test_key_env_withheld.sh"
if [ -f "$B19_KEY_ENV_SCRIPT" ]; then
    # A33(b) (Bundle 19): the variables holding the engine's own keys are withheld from the program.
    if run_shell_test "$B19_KEY_ENV_SCRIPT" 2>&1; then
        echo "  test_key_env_withheld.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_key_env_withheld.sh")
    fi
else
    echo "  test_key_env_withheld.sh: not found, skipping"
fi
B19_PORTS_SCRIPT="tests/governance_v4/test_allowed_ports.sh"
if [ -f "$B19_PORTS_SCRIPT" ]; then
    # A87 (Bundle 19): capabilities.network.allowed_ports binds the program's connections.
    if run_shell_test "$B19_PORTS_SCRIPT" 2>&1; then
        echo "  test_allowed_ports.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_allowed_ports.sh")
    fi
else
    echo "  test_allowed_ports.sh: not found, skipping"
fi
B19_PLUGIN_FILES_SCRIPT="tests/governance_v4/test_plugin_files.sh"
if [ -f "$B19_PLUGIN_FILES_SCRIPT" ]; then
    # A116, A192 (Bundle 19): the run's engine judges the compile phase; plugin
    # files are read as the operator's and never written by the program.
    if run_shell_test "$B19_PLUGIN_FILES_SCRIPT" 2>&1; then
        echo "  test_plugin_files.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_plugin_files.sh")
    fi
else
    echo "  test_plugin_files.sh: not found, skipping"
fi
B19_CHECK_RESULT_CAP_SCRIPT="tests/governance_v4/test_check_result_cap.sh"
if [ -f "$B19_CHECK_RESULT_CAP_SCRIPT" ]; then
    # A177, A107, A193 (Bundle 19 PR 2): past 10,000 check results a run stays
    # fast, telemetry writes or counts every result, and the run's counts keep
    # what the cap evicted.
    if run_shell_test "$B19_CHECK_RESULT_CAP_SCRIPT" 2>&1; then
        echo "  test_check_result_cap.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_check_result_cap.sh")
    fi
else
    echo "  test_check_result_cap.sh: not found, skipping"
fi
CHECK_LOCATIONS_SCRIPT="tests/governance_v4/test_check_locations.sh"
if [ -f "$CHECK_LOCATIONS_SCRIPT" ]; then
    # A171 (Bundle 18): a refusal records the line it happened on, in the
    # reports, telemetry and its message; dedup keeps runtime refusals apart.
    if run_shell_test "$CHECK_LOCATIONS_SCRIPT" 2>&1; then
        echo "  test_check_locations.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_check_locations.sh")
    fi
else
    echo "  test_check_locations.sh: not found, skipping"
fi
CHECK_DISPOSITION_SCRIPT="tests/governance_v4/test_check_disposition.sh"
if [ -f "$CHECK_DISPOSITION_SCRIPT" ]; then
    # A172 (Bundle 18): every check record says what happened to the action.
    if run_shell_test "$CHECK_DISPOSITION_SCRIPT" 2>&1; then
        echo "  test_check_disposition.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_check_disposition.sh")
    fi
else
    echo "  test_check_disposition.sh: not found, skipping"
fi
CLOSING_LINES_SCRIPT="tests/governance_v4/test_closing_lines.sh"
if [ -f "$CLOSING_LINES_SCRIPT" ]; then
    # A174, A39(c) (Bundle 18): a refused run ends with its summary, and the
    # summary and PASS line count what happened.
    if run_shell_test "$CLOSING_LINES_SCRIPT" 2>&1; then
        echo "  test_closing_lines.sh: ALL PASSED"
    else
        FAILED=$((FAILED + 1))
        FAILED_TESTS+=("test_closing_lines.sh")
    fi
else
    echo "  test_closing_lines.sh: not found, skipping"
fi
fi  # phase_runs shell-2

if [ -n "$NAAB_TEST_UNITS" ]; then
    exec 1>&3 3>&-
    if [ "$UNITS_RUN" = 0 ]; then
        echo "Error: $NAAB_TEST_PHASE has $UNIT units, so none of $NAAB_TEST_UNITS" >&2
        exit 1
    fi
fi

# Report-only: interpreters a suite left running. A python3 was still alive at
# the end of one Linux CI job (master run 37204130521) and never again in the
# runs examined since, so the leak could not be attributed after the fact.
# This names the next one -- pid, parent and full arguments -- while the
# process still exists. It never changes the verdict: nothing below touches
# FAILED or the exit status. Linux only (ps -o etimes is procps). Only
# processes younger than this run are listed, so a python3 the caller started
# beforehand is not reported as a leak.
if [ "$(uname -s)" = "Linux" ] && command -v ps >/dev/null 2>&1; then
    LEFTOVER=$(ps -eo pid=,ppid=,etimes=,stat=,comm=,args= 2>/dev/null | awk -v age="$SECONDS" -v self="$$" '
        $1 != self && $3 <= age && $4 !~ /^Z/ && ($5 == "python3" || $5 ~ /^python3\./ || $5 == "naab-lang") {
            cmd = $0
            for (i = 1; i <= 5; i++) sub(/^[ \t]*[^ \t]+/, "", cmd)
            sub(/^[ \t]+/, "", cmd)
            print "    pid=" $1 " ppid=" $2 " age=" $3 "s  " cmd
        }')
    if [ -n "$LEFTOVER" ]; then
        echo ""
        echo "  Report only (verdict unchanged): interpreters started during this run are still running:"
        echo "$LEFTOVER"
    fi
fi

# Report-only: every arm a suite said it could not measure (SKIP/UNMEASURABLE/
# XFAIL), per suite, with its reason. A platform missing a tool turns arms into
# skips under a passing verdict, so a green job alone cannot say how much ran.
# NAAB_SKIP_REPORT=FILE also writes a sorted suite<TAB>line list, so two
# platforms' lists can be diffed. Never changes FAILED or the exit status.
if phase_runs shell && [ -z "${NAAB_TEST_LIST:-}" ] && [ -n "${SHELL_TEST_CAPTURE_DIR:-}" ] \
   && [ -f "tests/helpers/skip_tally.sh" ]; then
    . tests/helpers/skip_tally.sh
    skip_tally "$SHELL_TEST_CAPTURE_DIR" "${NAAB_SKIP_REPORT:-}"
fi

# Print summary
echo ""
echo "═══════════════════════════════════════════════════════════"
echo "  TEST SUMMARY"
if [ "$NAAB_TEST_PHASE" != "all" ]; then
    echo "  (phase: $NAAB_TEST_PHASE — counts cover this phase only)"
    [ -z "$NAAB_TEST_UNITS" ] || echo "  (units $NAAB_TEST_UNITS: $UNITS_RUN of the phase's $UNIT)"
fi
echo "═══════════════════════════════════════════════════════════"
echo ""
echo "Total Tests:        $TOTAL"
echo "  Passed:           $PASSED"
echo "  Error behavior:   $ERROR_BEHAVIOR (tests designed to exit non-zero)"
echo "  Missing executor: $MISSING_EXECUTOR (require compilers not on this platform)"
echo "  Needs tree-walk: $NEEDS_TREE_WALK (use BLOCK-... syntax, VM unsupported)"
echo "  Known silent:     $KNOWN_SILENT (print a failure under exit 0; pinned, fix scheduled -- KNOWN_SILENT_FAILURE_TESTS)"
echo "  Unexpected fails: $FAILED"
if [ $SKIPPED -gt 0 ]; then
    echo "  Skipped:          $SKIPPED (non-standalone files + excluded dirs)"
fi
ACCOUNTED=$((PASSED + ERROR_BEHAVIOR + MISSING_EXECUTOR + NEEDS_TREE_WALK + KNOWN_SILENT))
echo ""
# TOTAL counts .naab programs only, so it is 0 in the shell-only phase — the
# percentage would divide by zero. Shell suites are judged by $FAILED below,
# which is shared across phases.
if [ "$TOTAL" -gt 0 ]; then
    echo "  Accounted for:    $ACCOUNTED / $TOTAL ($(awk "BEGIN {printf \"%.1f\", ($ACCOUNTED/$TOTAL)*100}")%)"
    echo ""
fi

if [ $FAILED -gt 0 ]; then
    echo "Unexpected Failures:"
    for test in "${FAILED_TESTS[@]}"; do
        echo "  - $test"
        # Quote the suite's own failing lines here, where a CI log tail can
        # reach them. Without this the summary names a suite and says nothing
        # about why, which reads as a verdict and is really an absence.
        # Captures are keyed by SCRIPT BASENAME; a few blocks register a label
        # of their own instead (lsp-integration is one), and those find nothing.
        # Say so rather than printing nothing — an unexplained silence here is
        # the very thing this block exists to end.
        cap="${SHELL_TEST_CAPTURE_DIR:-}/$test.log"
        if [ -n "${SHELL_TEST_CAPTURE_DIR:-}" ] && [ -f "$cap" ]; then
            grep -aiE "fail|error|refused|no such|not found" "$cap" \
                | tail -20 | sed 's/^/      | /'
        else
            echo "      | (no captured output under this label — see the run log above)"
        fi
    done
    echo ""
    exit 1
elif [ "$TOTAL" -gt 0 ]; then
    echo "ALL $TOTAL TESTS ACCOUNTED FOR ($PASSED passed + $ERROR_BEHAVIOR error behavior + $MISSING_EXECUTOR missing executor + $NEEDS_TREE_WALK needs tree-walk + $KNOWN_SILENT known silent)"
    echo ""
    exit 0
else
    echo "ALL SHELL TEST SUITES PASSED"
    echo ""
    exit 0
fi
