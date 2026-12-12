#!/usr/bin/env bash
# ============================================================
# test_await_precedence.sh -- `await` reads one operand (A230)
#
# THE DEFECTS
#
# (a) parseAwaitExpr() read its operand with parseLogicalOr(), so `await` bound
#     looser than every binary operator: "A=" + await f() + await g() awaited
#     `f() + await g()`. Observed on master e7603a44: the VM printed
#     "A=<Future:async fn f>y"; the tree-walker, which runs an async fn
#     synchronously (ASYNC-001), printed "A=xy".
# (b) The VM's `+` turned an un-awaited future into its display text and went
#     on ("<Future:async fn f>!"), where `*` and `-` already refuse one.
#
# THE FIX
#
# (a) `await` reads a unary operand (parseUnary()), as in JavaScript and Python:
#     `await f() + 1` is `(await f()) + 1`. (b) `+` with a future operand is a
#     type error that says to await it.
#
#   AP-01  VM: "A=" + await f() + await g() is A=xy
#   AP-02  tree-walker (audit): the same, A=xy (it was right before; control
#          that the program means what the arm says)
#   AP-03  VM: await n() * 2 + 1 is 9 and 1 + await n() is 5
#   AP-04  VM: "A=" + f() (not awaited) is a type error naming await, exit 1,
#          and no "<Future" text is printed
#   AP-04c CONTROL: "A=" + await f() runs (exit 0, A=x) under the same config
#   AP-05  CONTROL: `await` as a variable name still parses and prints
#   AP-06  the differential probe await_precedence.naab prints the same on
#          both engines
#
# Kill table (run by hand; observed 2026-12-12, all three killed):
#   K1  parseAwaitExpr() back to parseLogicalOr()        -> AP-01, AP-03, AP-06
#   K2  the VM's `+` future check removed                 -> AP-04
#   K3  the check refusing every `+` with a string        -> AP-01, AP-04c, AP-06
# ============================================================

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$ROOT/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

echo "=== await reads one operand (A230) ==="
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store                 # unsigned configs; no key installed here
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_await_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       /'; }

FNS='async fn f() { return "x" }
async fn g() { return "y" }
async fn n() { return 4 }'

# run ID MODE BODY [FLAGS] -> OUT (stdout+stderr, governance lines dropped), RC
run() {
    local d="$W/$1"; mkdir -p "$d"
    printf '{"mode": "%s", "security": {"sandbox_level": "elevated"}}\n' "$2" > "$d/govern.json"
    printf '%s\nmain {\n%s\n}\n' "$FNS" "$3" > "$d/p.naab"
    RC=0; OUT=$(cd "$d" && timeout 60s "$NAAB" run ${4:-} p.naab 2>&1) || RC=$?
    OUT=$(grep -v -E '^\[governance\]|^\[WARN\] Python support not available|^-- |^AUDIT|^  (Running|To enforce)' <<<"$OUT" | tr -d '\r')
}

run AP-01 enforce '    print("A=" + await f() + await g())'
if [ "$RC" -eq 0 ] && [ "$OUT" = "A=xy" ]; then pass AP-01 "VM: A=xy"
else fail AP-01 "expected A=xy (rc=$RC)" "$OUT"; fi

run AP-02 audit '    print("A=" + await f() + await g())' --tree-walk
if [ "$RC" -eq 0 ] && [ "$OUT" = "A=xy" ]; then pass AP-02 "tree-walker: A=xy"
else fail AP-02 "expected A=xy (rc=$RC)" "$OUT"; fi

run AP-03 enforce '    print(await n() * 2 + 1)
    print(1 + await n())'
if [ "$RC" -eq 0 ] && [ "$OUT" = $'9\n5' ]; then pass AP-03 "VM: await n() * 2 + 1 = 9, 1 + await n() = 5"
else fail AP-03 "expected 9 and 5 (rc=$RC)" "$OUT"; fi

run AP-04 enforce '    print("A=" + f())'
if [ "$RC" -eq 1 ] && grep -qi 'future' <<<"$OUT" && grep -q 'await' <<<"$OUT" && ! grep -q '<Future' <<<"$OUT"; then
    pass AP-04 "VM: adding an un-awaited future to a string is a type error that says to await it"
else fail AP-04 "expected exit 1, a type error naming await, no <Future text (rc=$RC)" "$OUT"; fi

run AP-04c enforce '    print("A=" + await f())'
if [ "$RC" -eq 0 ] && [ "$OUT" = "A=x" ]; then pass AP-04c "CONTROL: the awaited value adds to a string"
else fail AP-04c "expected A=x (rc=$RC)" "$OUT"; fi

run AP-05 enforce '    let await = "pending"
    print(await)'
if [ "$RC" -eq 0 ] && [ "$OUT" = "pending" ]; then pass AP-05 "CONTROL: await as a variable name"
else fail AP-05 "expected pending (rc=$RC)" "$OUT"; fi

P="$ROOT/tests/differential/corpus/await_precedence.naab"
d="$W/AP-06"; mkdir -p "$d/vm" "$d/tw"; cp "$P" "$d/vm/p.naab"; cp "$P" "$d/tw/p.naab"
printf '{"mode": "enforce", "security": {"sandbox_level": "elevated"}}\n' > "$d/vm/govern.json"
printf '{"mode": "audit", "security": {"sandbox_level": "elevated"}}\n' > "$d/tw/govern.json"
R1=0; V=$(cd "$d/vm" && timeout 60s "$NAAB" run p.naab 2>/dev/null) || R1=$?
R2=0; T=$(cd "$d/tw" && timeout 60s "$NAAB" run --tree-walk p.naab 2>/dev/null) || R2=$?
V=$(grep -v -E '^\[governance\]|^-- ' <<<"$V" | tr -d '\r'); T=$(grep -v -E '^\[governance\]|^-- |^AUDIT' <<<"$T" | tr -d '\r')
if [ "$R1" -eq 0 ] && [ "$R2" -eq 0 ] && [ -n "$V" ] && [ "$V" = "$T" ] && grep -q '^A=xy$' <<<"$V"; then
    pass AP-06 "the differential probe prints the same on both engines ($(wc -l <<<"$V") lines)"
else fail AP-06 "the engines differ (vm rc=$R1, tw rc=$R2)" "$(diff <(echo "$V") <(echo "$T"))"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
