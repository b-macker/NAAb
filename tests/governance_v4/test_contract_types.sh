#!/usr/bin/env bash
# ============================================================
# test_contract_types.sh -- a contract clause of a type its parser does not
# read refuses the config, never loads as no check (A287)
#
# contracts.functions is keyed by the program's function names, so the type
# walk in checkRestrictionTypes() (A111) judged nothing inside it, and the
# contracts parser reads each clause with one type test and drops anything
# else. Observed before this change: "must_call": "helper",
# "return_not_null": "true" and must_derive_from written as a list (A144's
# own example) each loaded with no word, and the program ran (exit 0).
#
#   CT-00  CONTROL: each clause written in the type its parser reads refuses
#          the program it guards (exit 3) -- the probes reach the checks
#   CT-01  must_call as a string: the config is refused (exit 4), the key named
#   CT-02  return_not_null as "true"
#   CT-03  must_derive_from as a list (A144's example)
#   CT-04  a must_derive_from entry's parameters as a string
#   CT-05  a function's contract that is not an object
#   CT-06  return_range with one element
#   CT-07  a must_produce case whose args is not a list
#   CT-08  return_length_min as a string, min_arity as a float
#   CT-12  a must_handle_case case whose expect is not "consistent" or
#          "different" (a number, a misspelling, none): the check acts on
#          those two only, so any other value checked nothing
#   CT-09  CONTROL: annotation keys (_comment) inside contracts.functions and
#          inside must_derive_from load, and the contract still enforces
#   CT-10  CONTROL: description (no check behind it) is not judged
#   CT-11  the shipped template (govern-template.json) still loads
#
# Kill table (each applied alone, naab-lang and naab-gov rebuilt, this suite
# run; observed 2026-12-12):
#   K1 the contracts block removed from checkRestrictionTypes  -> CT-01..CT-08 red
#   K2 the per-function object check removed                   -> CT-05 red
#   K3 the annotation skip removed                             -> CT-09 CT-11 red
#   K4 must_derive_from's object check removed                 -> CT-03 red
#   K5 must_handle_case's expect accepted as any string         -> CT-12 red
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-$REPO/build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="$(dirname "$NAAB")/naab-gov"
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_ctypes_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

echo "=== contract clause types (A287) ==="
if [ ! -x "$NAAB" ] || [ ! -x "$GOV" ]; then
    echo "  UNMEASURABLE: naab-lang or naab-gov not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

PROG='fn helper() { return 1 }
fn work() {
  return null
}
fn score(a, b) {
  return {"out": 42}
}
fn sized() {
  return ""
}
main {
  print(work())
  print(score(1, 2))
  print(sized())
  print("ran-ok")
}'

# run NAME FUNCTIONS_JSON -> RC, OUT
n=0
run() {
    n=$((n+1)); local d="$TEST_TMP/$n"; mkdir -p "$d"
    printf '{"version": "3.0", "mode": "enforce", "contracts": {"level": "hard", "functions": %s}}\n' "$1" > "$d/govern.json"
    printf '%s\n' "$PROG" > "$d/p.naab"
    OUT=$(cd "$d" && "$NAAB" run p.naab 2>&1); RC=$?
}
refused() {  # ARM FUNCTIONS_JSON KEY WHAT
    run "$2"
    if [ "$RC" = 4 ] && grep -qF "\"$3\" must be" <<<"$OUT" && ! grep -q 'ran-ok' <<<"$OUT"; then
        pass "$1" "$4: the config is refused, the key named"
    else
        fail "$1" "$4 was not refused as a config error" "rc=$RC $(grep -m1 -E 'must be|Governance error' <<<"$OUT")"
    fi
}

# ---- CT-00: the controls -----------------------------------------------------------------
ok0=1; detail=""
for spec in '{"work": {"must_call": ["helper"]}}|must call' \
            '{"work": {"return_not_null": true}}|expected non-null' \
            '{"score": {"must_derive_from": {"out": ["a", "b"]}}}|Derivation contract' \
            '{"sized": {"return_length_min": 1}}|sized'; do
    run "${spec%%|*}"
    if [ "$RC" != 3 ] || ! grep -qF "${spec##*|}" <<<"$OUT"; then ok0=0; detail="$detail [${spec%%|*} rc=$RC]"; fi
done
if [ "$ok0" = 1 ]; then pass CT-00 "CONTROL: each clause in its parser's type refuses the program it guards (exit 3)"
else fail CT-00 "a correctly typed clause did not refuse its program -- the probes measure nothing" "$detail"; fi

refused CT-01 '{"work": {"must_call": "helper"}}' "contracts.functions.work.must_call" "must_call as a string"
refused CT-02 '{"work": {"return_not_null": "true"}}' "contracts.functions.work.return_not_null" "return_not_null as \"true\""
refused CT-03 '{"score": {"must_derive_from": [{"return_key": "out", "params": ["a", "b"]}]}}' \
        "contracts.functions.score.must_derive_from" "must_derive_from as a list"
refused CT-04 '{"score": {"must_derive_from": {"out": "a"}}}' "contracts.functions.score.must_derive_from.out" \
        "a must_derive_from entry's parameters as a string"
refused CT-05 '{"work": "return_not_null"}' "contracts.functions.work" "a contract that is not an object"
refused CT-06 '{"work": {"return_range": [0]}}' "contracts.functions.work.return_range" "return_range with one element"
refused CT-07 '{"work": {"must_produce": [{"args": 2, "expect": 4}]}}' "contracts.functions.work.must_produce[].args" \
        "a must_produce case whose args is not a list"
run '{"sized": {"return_length_min": "1"}}'; rc1=$RC; o1=$OUT
run '{"work": {"min_arity": 1.5}}'; rc2=$RC; o2=$OUT
if [ "$rc1" = 4 ] && grep -qF '"contracts.functions.sized.return_length_min" must be' <<<"$o1" \
   && [ "$rc2" = 4 ] && grep -qF '"contracts.functions.work.min_arity" must be' <<<"$o2"; then
    pass CT-08 "return_length_min as a string and min_arity as a float are refused"
else
    fail CT-08 "a number written in the wrong form loaded" "rc=$rc1/$rc2"
fi

ok12=1; d12=""
for e in '"expect": 2' '"expect": "consitent"' '"inputs": ["a"]'; do
    case "$e" in '"inputs"'*) mh="{$e}" ;; *) mh="{\"inputs\": [\"a\", \"A\"], $e}" ;; esac
    run "{\"work\": {\"must_handle_case\": [$mh]}}"
    if [ "$RC" != 4 ] || ! grep -qF '"contracts.functions.work.must_handle_case[].expect" must be' <<<"$OUT"; then ok12=0; d12="$d12 [$e rc=$RC]"; fi
done
run '{"work": {"must_handle_case": [{"inputs": ["a", "A"], "expect": "consistent"}]}}'; rc12c=$RC
if [ "$ok12" = 1 ] && [ "$rc12c" != 4 ]; then
    pass CT-12 "a must_handle_case expect other than consistent/different (a number, a misspelling, none) is refused; consistent loads"
else
    fail CT-12 "an expect the check never acts on loaded, or a valid one was refused" "$d12 consistent_rc=$rc12c"
fi

# ---- CT-09 / CT-10: what must still load ---------------------------------------------------
run '{"_comment": "annotations are not functions", "score": {"must_derive_from": {"_comment": "nor return keys", "out": ["a", "b"]}}}'
if [ "$RC" = 3 ] && grep -qF 'Derivation contract' <<<"$OUT"; then
    pass CT-09 "CONTROL: _comment keys load, and the contract beside them still enforces"
else
    fail CT-09 "an annotation key was judged as a contract" "rc=$RC $(grep -m1 'must be' <<<"$OUT")"
fi
run '{"work": {"description": 3, "return_not_null": true}}'
if [ "$RC" = 3 ] && grep -qF 'expected non-null' <<<"$OUT"; then
    pass CT-10 "CONTROL: a description of another type is not judged (no check is behind it)"
else
    fail CT-10 "a description refused the config or stopped the check" "rc=$RC"
fi

# ---- CT-11: the template ----------------------------------------------------------------
TD="$TEST_TMP/tpl"; mkdir -p "$TD"
python3 -I -c '
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
d.pop("extends", None)
json.dump(d, open(sys.argv[2], "w", encoding="utf-8"))' "$REPO/govern-template.json" "$TD/govern.json"
OUT=$(cd "$TD" && "$GOV" diff govern.json govern.json 2>&1); RC=$?
if ! python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); sys.exit(0 if "_comment_v5" in d.get("contracts",{}).get("functions",{}) or any(k.startswith("_") for k in d.get("contracts",{}).get("functions",{})) else 1)' "$TD/govern.json"; then
    unm CT-11 "the template holds no annotation key in contracts.functions any more -- the arm measures nothing"
elif [ "$RC" != 4 ]; then
    pass CT-11 "the shipped template, its contracts annotations included, still loads (naab-gov diff rc=$RC)"
else
    fail CT-11 "the template is refused" "$(grep -m1 -E 'must be|Error' <<<"$OUT")"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ] && [ "$UNM" = 0 ]
