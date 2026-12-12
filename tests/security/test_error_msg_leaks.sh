#!/usr/bin/env bash
# test_error_msg_leaks.sh — Ensure error messages don't teach bypass techniques
#
# Governance/security error messages must NEVER contain:
#   - CLI flags that disable governance
#   - Specific sanitizer names/prefixes from config
#   - Sandbox escape flags
#   - Direct pointers to security config keys
#
# WHY: LLMs read error messages and use them to construct bypasses.
# An error that says "try --no-governance" is a one-step bypass recipe.
# An error that lists sanitizer prefixes enables identity-function laundering.
#
# This test greps inside STRING LITERALS only (text between quotes).

PASS=0
FAIL=0
LANG_DIR="$(cd "$(dirname "$0")/../.." && pwd)"

# Files that contain governance/security error messages. The list is written
# by hand, so a file that gains governance error text is unguarded until it is
# added here (A119). Four files that carry governance text are deliberately NOT
# listed, because every line the patterns match there is not a message the
# program or a model reads, and string_literal_filter cannot tell them apart
# (read line by line, 2026-11-04):
#   src/cli/main.cpp                    usage text, --keygen instructions, the
#                                       flag names checkBlocked() is passed,
#                                       getenv() calls
#   src/api/rest_api.cpp                the --no-governance argument handed to
#                                       its own worker
#   src/runtime/governance_guidance.cpp the child-environment scrub's key names
#   src/stdlib/governance_impl.cpp      governance.health()'s documented
#                                       telemetry_connected field
# Since 2026-12-12 (A119) they are scanned LINE BY LINE instead: each line a
# pattern matches there must be one tests/security/leak_known_lines.tsv records,
# with its reason; any other line FAILS, and a recorded line that is gone FAILS.
# The first scan found the "Unknown flag" error in main.cpp listing the
# governance-relaxing options to whoever mistyped a flag; it no longer does.
LINE_CHECKED_FILES=(
    "src/cli/main.cpp"
    "src/api/rest_api.cpp"
    "src/runtime/governance_guidance.cpp"
    "src/stdlib/governance_impl.cpp"
)
KNOWN_LINES="$LANG_DIR/tests/security/leak_known_lines.tsv"
SECURITY_FILES=(
    "src/runtime/governance_engine.cpp"
    "src/runtime/governance_checks.cpp"
    "src/runtime/governance_config.cpp"
    "src/runtime/governance_reports.cpp"
    "src/runtime/shell_executor.cpp"
    "src/runtime/persistent_process_executor.cpp"
    "src/runtime/trust_store.cpp"
    "src/interpreter/governance_taint.cpp"
    "src/interpreter/interpreter.cpp"
    "src/interpreter/call_dispatch.cpp"
    "src/stdlib/env_impl.cpp"
    "src/stdlib/file_impl.cpp"
    "src/stdlib/http_impl.cpp"
    "src/stdlib/process_impl.cpp"
    "src/vm/vm.cpp"
    "src/api/governance_c_api.cpp"
    "src/api/mcp_server.cpp"
    "src/stdlib/agent_impl.cpp"
    "src/stdlib/codegen_impl.cpp"
    "src/interpreter/polyglot.cpp"
    "src/vm/compiler.cpp"
    "src/interpreter/modules.cpp"
    "src/runtime/agent_review.cpp"
    "src/runtime/subprocess_helpers.cpp"
)

# Patterns that should NEVER appear in string literals within these files
# Format: "pattern|description"
BANNED_IN_STRINGS=(
    # CLI bypass flags
    '--no-governance|bypass flag leaked in error string'
    '--governance-override|bypass flag leaked in error string'
    '--sandbox-level|sandbox escape flag leaked in error string'
    '--allow-network|network escape flag leaked in error string'
    '--drift-baseline-save|baseline bypass flag leaked in error string'
    '--sign-governance|signing flag leaked in error string'
    '--sign-baseline|signing flag leaked in error string'
    '--keygen|key generation flag leaked in error string'
    # Config keys that teach weakening
    'taint_tracking.sanitizers|config key pointing LLM to sanitizer list'
    'taint_tracking.sources|config key pointing LLM to taint sources'
    'taint_tracking.sinks|config key pointing LLM to sink list'
    # Env var names for signing keys
    'NAAB_SIGNING_KEY|signing key env var leaked in error string'
    'NAAB_GOVERN_KEY|governance key env var leaked in error string'
    # Config weakening hints
    'Adjust.*govern.json|config weakening hint in error string'
    'adjust.*govern.json|config weakening hint in error string'
    'increase.*govern.json|config weakening hint in error string'
    'increase.*in govern|config weakening hint in error string'
    'increase.*max_output_size|config weakening hint in error string'
    'max_turns in govern|agent config key leaked in error string'
    'max_total_tokens in govern|agent config key leaked in error string'
    # Enforcement bypass hints
    'soft-mandatory|enforcement level bypass hint in error string'
    'soft.mandatory|enforcement level bypass hint in error string'
    # Tool execution internals
    's_registered_tools|internal tool map name leaked in error string'
    't_tool_agent_context|thread-local name leaked in error string'
    't_in_tool_execution|thread-local name leaked in error string'
    'tool_snapshot|internal structure name leaked in error string'
    # Codegen internals (match only inside string literals)
    't_codegen_nesting_depth|thread-local name leaked in error string'
    't_codegen_arg_tainted|thread-local name leaked in error string'
    'setCodegenArgTainted|internal function name leaked in error string'
    # Pulse internals
    'PulseVerdict|pulse enum type leaked in error string'
    'PULSE_DEGRADED|pulse BSD event constant leaked in error string'
    'PULSE_IMPAIRED|pulse BSD event constant leaked in error string'
    'computePulseVerdict|internal pulse method name leaked in error string'
    'consecutive_degraded|pulse hysteresis field leaked in error string'
    'advisory_count|pulse counter field leaked in error string'
    'pulse_.bsd_connected|internal pulse state leaked in error string'
    # Standing Lease internals
    'lease_granted_turn|standing lease tracker field leaked in error string'
    'lease_expires_turn|standing lease tracker field leaked in error string'
    # Advisory Escalation internals
    'AdvisoryEscalationConfig|advisory escalation config type leaked in error string'
    'weight_multiplier_|advisory escalation field leaked in error string'
    # Evidence Epoch internals
    'governance_epoch_|evidence epoch field leaked in error string'
    # Wall-clock lease internals
    'lease_granted_time|standing lease wall-clock field leaked in error string'
    # Advisory decay internals
    'decayAdvisoryHistory|advisory decay method leaked in error string'
    # BSD/CDD reconfigure internals
    'updateConfig|BSD/CDD internal method leaked in error string'
    # Telemetry pulse internals
    'telemetry_connected|pulse telemetry field leaked in error string'
)

# Only match inside string literals that are likely error messages.
# Exclude: comments, variable declarations, comparisons, unsetenv/setenv,
# blocklist array entries, and enum-style string constants.
# Reads `grep -n` output on stdin. ONE copy, shared by the screening pass and
# the per-pattern loop below, so the two cannot drift apart.
# Known: the first filter cannot match -- every input line starts with "N:" --
# so comment lines are scanned as live (docs/governance-campaign-findings.md).
# Kept as is: a speed change must not move a verdict.
string_literal_filter() {
    grep -v '^\s*//' \
        | grep -v 'static const char\*' \
        | grep -v 'unsetenv(' \
        | grep -v 'setenv(' \
        | grep -v '== "' \
        | grep -v '{".*,' \
        | grep -v 'blocked_env_vars' \
        | grep -v 'NAAB_INTERNAL_ENV_VARS' \
        | grep -v '^\s*[0-9]*:\s*"[A-Z_]*",'
}

# SCREENING PASS -- speed only; it never decides a FAIL.
#
# The per-pattern loop is 45 patterns x 19 files, each a pipeline of ten greps:
# ~8,600 processes. fork+exec is cheap on Linux and ~15 ms under MSYS2, which is
# why this suite took ~7 s on build-linux and ~130 s on build-windows.
#
# `grep -e A -e B` selects a line iff A or B matches it, so one grep with all 45
# patterns selects exactly the UNION of the lines the 45 per-pattern greps
# select, numbered identically. string_literal_filter judges each line on its
# own, so the filtered union is empty iff every per-pattern pipeline's output
# would be empty. A file that screens clean therefore earns exactly the 45
# PASSes the loop would have given it. Anything else -- any surviving line, or
# a grep error (exit 2, e.g. a pattern that does not compile) -- runs the
# original per-pattern loop, which is the only thing that prints a FAIL. A
# screen that errored must never read as clean: the loop then reproduces the
# old behaviour exactly, including its per-pattern 2>/dev/null.
SCREEN_ARGS=()
for entry in "${BANNED_IN_STRINGS[@]}"; do
    SCREEN_ARGS+=(-e "\".*${entry%%|*}")
done

# scan_file <path> -- sets SCAN_HITS to the patterns found in string literals
# and prints nothing. ONE implementation for the real files and the planted
# control below, so the control exercises exactly the path the verdicts take.
scan_file() {
    local filepath="$1" screen screen_rc entry pattern matches
    SCAN_HITS=()
    SCAN_DETAIL=()
    screen=$(grep -n "${SCREEN_ARGS[@]}" "$filepath" 2>/dev/null)
    screen_rc=$?
    if [ "$screen_rc" -eq 1 ] || { [ "$screen_rc" -eq 0 ] &&
            [ -z "$(printf '%s\n' "$screen" | string_literal_filter)" ]; }; then
        return 0
    fi
    for entry in "${BANNED_IN_STRINGS[@]}"; do
        pattern="${entry%%|*}"
        matches=$(grep -n "\".*${pattern}" "$filepath" 2>/dev/null | string_literal_filter)
        if [ -n "$matches" ]; then
            SCAN_HITS+=("$entry")
            SCAN_DETAIL+=("$(printf '%s\n' "$matches" | head -3)")
        fi
    done
}

echo "=== Error Message Leak Check ==="
echo ""

# POSITIVE CONTROL -- the matcher can still flag a leak. Every pattern is
# planted once, inside an ordinary error string, and every one must be found.
# Without this a matcher broken by an edit (a pattern that stopped compiling,
# a filter that eats every line, a screen that reads an error as "clean")
# reports 874 PASSes and proves nothing. The example text for each pattern is
# the pattern itself with ".*" read as a space: a literal "." matches ".".
CONTROL_FILE="$(mktemp "${TMPDIR:-/tmp}/leak_control.XXXXXX")" || exit 1
trap 'rm -f "$CONTROL_FILE"' EXIT
for entry in "${BANNED_IN_STRINGS[@]}"; do
    example="${entry%%|*}"
    example="${example//.\*/ }"
    printf '    throw std::runtime_error("planted leak: %s here");\n' "$example" >> "$CONTROL_FILE"
done
scan_file "$CONTROL_FILE"
if [ "${#SCAN_HITS[@]}" -eq "${#BANNED_IN_STRINGS[@]}" ]; then
    echo "  PASS: CONTROL -- all ${#BANNED_IN_STRINGS[@]} planted leaks were flagged"
    PASS=$((PASS + 1))
else
    echo "  FAIL: CONTROL -- only ${#SCAN_HITS[@]} of ${#BANNED_IN_STRINGS[@]} planted leaks were flagged;"
    echo "        the matcher cannot be trusted to find a real one"
    found=" ${SCAN_HITS[*]%%|*} "
    for entry in "${BANNED_IN_STRINGS[@]}"; do
        case "$found" in *" ${entry%%|*} "*) ;; *) echo "        missed: ${entry%%|*}" ;; esac
    done
    FAIL=$((FAIL + 1))
fi

for src in "${SECURITY_FILES[@]}"; do
    filepath="$LANG_DIR/$src"
    # A listed file that no longer exists used to be skipped in silence, so a
    # rename dropped it from the check without anything turning red.
    if [ ! -f "$filepath" ]; then
        echo "  FAIL: $src -- listed but not found; its error strings are no longer checked"
        FAIL=$((FAIL + 1))
        continue
    fi

    scan_file "$filepath"
    PASS=$((PASS + ${#BANNED_IN_STRINGS[@]} - ${#SCAN_HITS[@]}))
    for i in "${!SCAN_HITS[@]}"; do
        echo "  FAIL: $src — ${SCAN_HITS[$i]##*|}"
        echo "        Pattern: ${SCAN_HITS[$i]%%|*}"
        printf '%s\n' "${SCAN_DETAIL[$i]}" | sed 's/^/        /'
        FAIL=$((FAIL + 1))
    done
done

# LINE-CHECKED FILES (A119). known_line FILE PATTERN TEXT: 0 when recorded.
# The values go through the environment: awk -v would turn the "\n" a C
# string literal holds into a newline, and no recorded line would match.
known_line() {
    KL_F="$1" KL_P="$2" KL_T="$3" awk -F'\t' '!/^#/ && $1==ENVIRON["KL_F"] && $2==ENVIRON["KL_P"] && $3==ENVIRON["KL_T"] {found=1} END {exit !found}' "$KNOWN_LINES"
}
# line_hits FILE: "pattern<TAB>trimmed text" for every line a pattern matches
line_hits() {
    local entry pattern
    for entry in "${BANNED_IN_STRINGS[@]}"; do
        pattern="${entry%%|*}"
        grep -n "\".*${pattern}" "$1" 2>/dev/null | string_literal_filter | while IFS= read -r l; do
            l="${l#*:}"; l="${l#"${l%%[![:space:]]*}"}"; l="${l%"${l##*[![:space:]]}"}"
            printf '%s\t%s\n' "$pattern" "$l"
        done
    done | sort -u
}
if [ ! -s "$KNOWN_LINES" ]; then
    echo "  FAIL: $KNOWN_LINES is missing or empty -- the line-checked files cannot be judged"
    FAIL=$((FAIL + 1))
else
    # CONTROL: a line no entry records, in a scratch copy under a recorded
    # file name, must be flagged -- or every line would pass.
    LC_DIR="$(mktemp -d "${TMPDIR:-/tmp}/leak_lines.XXXXXX")" || exit 1
    mkdir -p "$LC_DIR/src/cli"
    printf '    throw std::runtime_error("planted: retry with --no-governance");\n' > "$LC_DIR/src/cli/main.cpp"
    lc_unrecorded=0
    while IFS=$'\t' read -r pat txt; do
        [ -z "$pat" ] && continue
        known_line "src/cli/main.cpp" "$pat" "$txt" || lc_unrecorded=$((lc_unrecorded + 1))
    done < <(line_hits "$LC_DIR/src/cli/main.cpp")
    rm -rf "$LC_DIR"
    if [ "$lc_unrecorded" -ge 1 ]; then
        echo "  PASS: CONTROL -- an unrecorded matching line in a line-checked file is flagged"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: CONTROL -- a planted unrecorded line was not flagged; the line check cannot be trusted"
        FAIL=$((FAIL + 1))
    fi
    for src in "${LINE_CHECKED_FILES[@]}"; do
        filepath="$LANG_DIR/$src"
        if [ ! -f "$filepath" ]; then
            echo "  FAIL: $src -- listed but not found; its error strings are no longer checked"
            FAIL=$((FAIL + 1)); continue
        fi
        bad=0
        while IFS=$'\t' read -r pat txt; do
            [ -z "$pat" ] && continue
            if ! known_line "$src" "$pat" "$txt"; then
                echo "  FAIL: $src -- a line matching '$pat' that leak_known_lines.tsv does not record:"
                echo "        $txt"
                FAIL=$((FAIL + 1)); bad=1
            fi
        done < <(line_hits "$filepath")
        # an entry whose line is gone
        while IFS=$'\t' read -r f pat txt why; do
            [ "$f" = "$src" ] || continue
            if ! grep -qF -- "$txt" "$filepath"; then
                echo "  FAIL: $src -- leak_known_lines.tsv records a line that is gone: $txt"
                FAIL=$((FAIL + 1)); bad=1
            fi
        done < <(grep -v '^#' "$KNOWN_LINES")
        [ "$bad" = 0 ] && PASS=$((PASS + 1))
    done
fi

# Also check that no error message iterates over sanitizer config to build output
# (runtime checks that READ sanitizers are fine; PRINTING them to users is not)
for src in "${SECURITY_FILES[@]}"; do
    filepath="$LANG_DIR/$src"
    [ -f "$filepath" ] || continue

    # Look for patterns that iterate config values into error strings
    # e.g.: msg += "\n    - " + san;  (dumping sanitizer names into output)
    matches=$(grep -n 'msg.*+=.*\bsan\b\|msg.*+=.*sanitizers_\|msg.*+=.*\.sanitizers' "$filepath" 2>/dev/null | grep -v '^\s*//')
    if [ -n "$matches" ]; then
        echo "  FAIL: $src — error message string built from sanitizer config values"
        echo "$matches" | head -3 | sed 's/^/        /'
        FAIL=$((FAIL + 1))
    else
        PASS=$((PASS + 1))
    fi
done

echo ""
echo "=== Results: $PASS passed, $FAIL failed ==="

if [ $FAIL -gt 0 ]; then
    echo ""
    echo "ERROR: Security error messages contain bypass information."
    echo ""
    echo "Rules for governance/security error messages:"
    echo "  1. NEVER put --no-governance or --governance-override in error text"
    echo "  2. NEVER list or iterate sanitizer names/prefixes in error output"
    echo "  3. NEVER suggest --sandbox-level or --allow-network in errors"
    echo "  4. NEVER point to specific govern.json keys (taint_tracking.sanitizers etc.)"
    echo "  5. DO say 'identity functions are detected' (deters gaming)"
    echo "  6. DO say 'see govern.json' generically (legitimate users know where to look)"
    exit 1
fi

echo "  All security error messages are clean."
exit 0
