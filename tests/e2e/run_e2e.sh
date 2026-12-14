#!/usr/bin/env bash
# A/B end-to-end conformance: one application (tests/e2e/app_a, app_b -- the
# same program under a strict and an advisory govern.json) must run to its end
# with every check passing, and print the same functional output, under both.
#
# A300: this script ran nowhere, and both apps had been refused at config load
# (CONTRA-001: shell among the allowed languages with shell disabled) since
# that check existed, while its parity line still printed PASS -- two empty
# outputs compare equal. It also rewrote a tracked log. Now:
#   E2E-01  app A runs to its end: exit 0 and "E2E RESULT: N/N passed"
#   E2E-02  app B the same
#   E2E-03  the two functional outputs are identical (governance lines and
#           each app's header removed), and neither is empty
# The trust store is isolated (unsigned configs), and the log goes to
# $E2E_LOG or a temporary file, never into the tree.
#
# Kill table (each turns the named arm red; revert-checked):
#   K1  a dead interpreter (prints nothing, exits 0)          -> E2E-01, E2E-02, E2E-03
#   K2  app B's config refused at load (shell put back)       -> E2E-02
#   K3  the VM checks no declared type (call and return check
#       removed, A310; either alone still catches P5.11)          -> E2E-01, E2E-02
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$REPO/build/naab-lang}}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store   # the apps' configs are unsigned

LOG="${E2E_LOG:-$(mktemp "${TMPDIR:-/tmp}/naab_e2e_XXXXXX.log")}"
: > "$LOG"
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }

# run_app NAME -> OUT RC (from the repo root, as a user would; discovery finds
# the app's own govern.json from the script's directory)
run_app() {
    OUT="$(cd "$REPO" && timeout 120 "$NAAB" "$SCRIPT_DIR/$1/main.naab" 2>&1)"; RC=$?
    { echo "--- $1 (exit $RC) ---"; printf '%s\n' "$OUT"; } >> "$LOG"
}
# full_result OUT -> 0 when "E2E RESULT: N/N passed" with N > 0
full_result() {
    local line; line="$(grep -m1 '^E2E RESULT:' <<<"$1")"
    [[ "$line" =~ ^E2E\ RESULT:\ ([0-9]+)/([0-9]+)\ passed ]] || return 1
    [ "${BASH_REMATCH[2]}" -gt 0 ] && [ "${BASH_REMATCH[1]}" = "${BASH_REMATCH[2]}" ]
}
functional() {  # OUT -> the lines both apps must print alike
    grep -v -e '^=== E2E App' -e '^\[governance\]' -e '^\[hint\]' -e '^       ' \
            -e '^-- Governance' -e '^Shell cwd' <<<"$1" || true
}

echo "=== A/B end-to-end conformance (A300) ==="
run_app app_a; A_OUT="$OUT"; A_RC=$RC
run_app app_b; B_OUT="$OUT"; B_RC=$RC

if [ "$A_RC" = 0 ] && full_result "$A_OUT"; then pass E2E-01 "app A (strict) runs to its end, every check passing"
else fail E2E-01 "app A did not finish clean" "exit $A_RC; $(grep -m1 -E '^E2E RESULT|^Error|Rule:' <<<"$A_OUT")"; fi
if [ "$B_RC" = 0 ] && full_result "$B_OUT"; then pass E2E-02 "app B (advisory) runs to its end, every check passing"
else fail E2E-02 "app B did not finish clean" "exit $B_RC; $(grep -m1 -E '^E2E RESULT|^Error|Rule:' <<<"$B_OUT")"; fi

A_FUNC="$(functional "$A_OUT")"; B_FUNC="$(functional "$B_OUT")"
if [ -n "$A_FUNC" ] && [ "$A_FUNC" = "$B_FUNC" ]; then
    pass E2E-03 "the two apps print the same functional output ($(wc -l <<<"$A_FUNC") lines)"
else
    fail E2E-03 "the functional outputs differ, or are empty" \
        "$(diff <(printf '%s\n' "$A_FUNC") <(printf '%s\n' "$B_FUNC") | head -4 | tr '\n' ' ')"
fi

echo ""
if [ "$FAIL" -eq 0 ] && [ -z "${E2E_LOG:-}" ]; then rm -f "$LOG"
else echo "  log: $LOG"; fi
echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
