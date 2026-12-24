#!/usr/bin/env bash
# ============================================================
# test_output_baseline_inputs.sh -- output baselines judge what they recorded
# (A143, A290)
#
# THE DEFECTS (observed on master e7603a44)
#
# (a) A143: a block's baseline key was its language, text and line, not the
#     values bound into it, so a recording run compared a block's second call
#     with its first: `<<python[n]>> n * n` over [2, 3] was refused, "expected
#     '4', got '9'" (HARD under baselines.level hard).
# (b) A143: a run that checks and does not record passed every block nobody had
#     recorded: --governance-check-baselines over a new block exited 0.
# (c) A290: the baselines file was not engine state. A program that rewrote it
#     before its first block passed a check run with any output: a changed
#     output was refused (exit 3); the same program writing the file first
#     exited 0.
#
# THE FIX
#
# (a) a block with bound variables is keyed by them too (":in=" and a hash of
#     the names and values, dict keys sorted); a block with none keeps its key.
#     An entry this run recorded is not compared in this run; entries from
#     earlier runs are, as before.
# (b) a run that checks without recording refuses a block with no baseline, at
#     baselines.level; --governance-check-baselines turns auto_record off
#     unless --governance-record-baselines is also given.
# (c) the baselines file joins the engine-state paths (governance.state_files,
#     HARD); reads stay allowed; also when only a flag switches baselines on.
#
#   OB-00  CONTROL: a <<python[n]>> block returns its value here (else every
#          arm is UNMEASURABLE)
#   OB-01  a recording run over n = 2, 3: runs, and records one baseline per
#          input (2 entries)
#   OB-01c a check run over the same inputs, unchanged, runs (it follows
#          OB-01's recording, so it is red wherever OB-01 is)
#   OB-02  a recording run calling one block twice with the SAME input and a
#          different output: not compared within the run (runs; the first
#          output is the one recorded)
#   OB-02c CONTROL: a check run then refuses the changed output (earlier runs'
#          entries are compared)
#   OB-03  --governance-check-baselines over a block never recorded: refused
#          (exit 3, "No recorded baseline"), the print after it never runs
#   OB-04  the same under the config alone (enabled, no auto_record): refused
#   OB-04c CONTROL: config auto_record true, no flag: recorded and runs
#   OB-05  the check flag with config auto_record true: refused (the flag turns
#          recording off)
#   OB-05c CONTROL: the check and record flags together: recorded and runs
#   OB-06  a program write over the baselines file: refused (exit 3,
#          governance.state_files) and the file unchanged
#   OB-06a the same through the absolute path
#   OB-06r CONTROL: file.read of the baselines file is allowed
#   OB-06f only --governance-check-baselines switches baselines on: the write
#          is still refused
#   OB-06o CONTROL: baselines off, the same path is an ordinary file
#   OB-07  dict inputs: the same dict built in another key order checks
#          against the same baseline (the key sorts dict keys)
#   OB-08  a mismatch shows its values through contractShownValue(): a
#          secret-shaped output is withheld under no_secrets (it was printed in
#          full, into telemetry and the reports too)
#   OB-08c CONTROL: an ordinary changed output is shown -- the probe reads the
#          values at all
#
# Kill table (src/runtime/governance_reports.cpp / governance_engine.cpp, run
# by hand):
#   K1  no ":in=" in the key                                  -> OB-01, OB-01c
#   K2  same-run recordings compared                          -> OB-02
#   K3  an unrecorded key passes when not recording            -> OB-03, OB-04, OB-05
#   K4  the check flag leaves auto_record as configured        -> OB-05
#   K5  protectOutputBaselinesFile() not called at load        -> OB-06, OB-06a
#   K6  ... not called from setStartupBaselineFlags()          -> OB-06f
#   K7  dict inputs keyed by their own text (unsorted)         -> OB-07
#   K8  the mismatch shows its two values raw                  -> OB-08
# Observed 2026-12-12: all seven killed.
# ============================================================

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$ROOT/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
PY="$(command -v python3 || command -v python)"

echo "=== Output baselines judge what they recorded (A143, A290) ==="
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/native_path.sh"
isolate_trust_store                 # unsigned configs; no key installed here
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_obinputs_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2 -- UNMEASURABLE"; }

BASE='"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "write"}}'
# proj ID EXTRA-JSON PROGRAM -> D
proj() {
    D="$W/$1"; mkdir -p "$D"
    printf '{%s%s}\n' "$BASE" "$2" > "$D/govern.json"
    printf '%s\n' "$3" > "$D/p.naab"
}
run() { RC=0; OUT=$(cd "$D" && timeout 120s "$NAAB" run "$@" p.naab 2>&1) || RC=$?; }
entries() {  # number of saved baselines in D
    "$PY" -c 'import json,sys
print(len(json.load(sys.stdin).get("entries",{})))' < "$D/.naab/baselines.json" 2>/dev/null || echo 0
}
refused_none() { [ "$RC" -eq 3 ] && grep -q 'No recorded baseline' <<<"$OUT" && ! grep -q '^END$' <<<"$OUT"; }
ran() { [ "$RC" -eq 0 ] && grep -q '^END$' <<<"$OUT"; }

SQ='main {
    for n in [2, 3] {
        let r = <<python[n]
n * n
>>
        print("SQ=" + r)
    }
    print("END")
}'

# OB-00 CONTROL
proj OB-00 "" "$SQ"; run
if ! ran || ! grep -q '^SQ=9$' <<<"$OUT"; then
    for a in OB-00 OB-01 OB-01c OB-02 OB-02c OB-03 OB-04 OB-04c OB-05 OB-05c OB-06 OB-06a OB-06r OB-06f OB-06o OB-07 OB-08 OB-08c; do
        skip "$a" "a <<python[n]>> block does not return its value here (rc=$RC)"
    done
    echo ""; echo "Results: 0 passed, 0 failed, $SKIP unmeasurable"; exit 0
fi
pass OB-00 "CONTROL: a bound python block returns its value"

# OB-01 / OB-01c
proj OB-01 ', "baselines": {"enabled": true, "level": "hard"}' "$SQ"
run --governance-record-baselines
if ran && [ "$(entries)" = 2 ]; then pass OB-01 "a recording run over two inputs runs and records one baseline per input"
else fail OB-01 "expected a clean run and 2 entries (rc=$RC, entries=$(entries))" "$OUT"; fi
run --governance-check-baselines
if ran; then pass OB-01c "CONTROL: a check run over the recorded inputs runs"
else fail OB-01c "the check refused recorded, unchanged outputs (rc=$RC)" "$OUT"; fi

# OB-02 / OB-02c: one block, the same input twice, a different output each time
TWICE='use file
fn probe(n) {
    let r = <<python[n]
str(n) + open("val.txt").read().strip()
>>
    return r
}
main {
    file.write("val.txt", "A")
    print("P=" + probe(1))
    file.write("val.txt", "B")
    print("P=" + probe(1))
    print("END")
}'
proj OB-02 ', "baselines": {"enabled": true, "level": "hard"}' "$TWICE"
run --governance-record-baselines
if ran && grep -q '^P=1B$' <<<"$OUT" && [ "$(entries)" = 1 ] && grep -q '"1A"' "$D/.naab/baselines.json"; then
    pass OB-02 "a recording run does not compare a block with its own earlier call (first output recorded)"
else fail OB-02 "expected a clean run recording 1A (rc=$RC, entries=$(entries))" "$OUT"; fi
run --governance-check-baselines
if [ "$RC" -eq 3 ] && grep -q 'Baseline mismatch' <<<"$OUT" && ! grep -q '^END$' <<<"$OUT"; then
    pass OB-02c "CONTROL: a later check run compares against the recorded baseline and refuses 1B"
else fail OB-02c "expected the check to refuse the changed output (rc=$RC)" "$OUT"; fi

NEW='main {
    let r = <<python
40 + 2
>>
    print("NEW=" + r)
    print("END")
}'
# OB-03
proj OB-03 "" "$NEW"; run --governance-check-baselines
if refused_none; then pass OB-03 "the check flag refuses a block never recorded"
else fail OB-03 "expected exit 3, No recorded baseline, and the program stopped (rc=$RC)" "$OUT"; fi

# OB-04 / OB-04c
proj OB-04 ', "baselines": {"enabled": true, "level": "hard"}' "$NEW"; run
if refused_none; then pass OB-04 "the config alone (enabled, not recording) refuses a block never recorded"
else fail OB-04 "expected the unrecorded block refused (rc=$RC)" "$OUT"; fi
proj OB-04c ', "baselines": {"enabled": true, "level": "hard", "auto_record": true}' "$NEW"; run
if ran && [ "$(entries)" = 1 ]; then pass OB-04c "CONTROL: auto_record records the block and runs"
else fail OB-04c "expected a recorded block and a clean run (rc=$RC, entries=$(entries))" "$OUT"; fi

# OB-05 / OB-05c
proj OB-05 ', "baselines": {"enabled": true, "auto_record": true}' "$NEW"; run --governance-check-baselines
if refused_none && [ "$(entries)" = 0 ]; then pass OB-05 "the check flag turns auto_record off: refused, nothing recorded"
else fail OB-05 "expected a refusal and no entry (rc=$RC, entries=$(entries))" "$OUT"; fi
proj OB-05c ', "baselines": {"enabled": true}' "$NEW"; run --governance-check-baselines --governance-record-baselines
if ran && [ "$(entries)" = 1 ]; then pass OB-05c "CONTROL: check and record together record the block and run"
else fail OB-05c "expected a recorded block and a clean run (rc=$RC, entries=$(entries))" "$OUT"; fi

# OB-06*: the baselines file is engine state
seed_baselines() { mkdir -p "$D/.naab"; printf '{"entries": {}, "version": "1.0"}\n' > "$D/.naab/baselines.json"; }
sum() { cksum < "$1" 2>/dev/null; }
WRITE='use file
main {
    file.write(".naab/baselines.json", "{\"entries\": {}}")
    print("END")
}'
proj OB-06 ', "baselines": {"enabled": true}' "$WRITE"; seed_baselines; before=$(sum "$D/.naab/baselines.json"); run
if [ "$RC" -eq 3 ] && grep -q 'governance.state_files' <<<"$OUT" && [ "$before" = "$(sum "$D/.naab/baselines.json")" ]; then
    pass OB-06 "a program write over the baselines file is refused and the file is unchanged"
else fail OB-06 "expected exit 3, governance.state_files, the file unchanged (rc=$RC)" "$OUT"; fi

proj OB-06a ', "baselines": {"enabled": true}' "use file
main {
    file.write(\"$(native_path "$W/OB-06a")/.naab/baselines.json\", \"{}\")
    print(\"END\")
}"; seed_baselines; before=$(sum "$D/.naab/baselines.json"); run
if [ "$RC" -eq 3 ] && grep -q 'governance.state_files' <<<"$OUT" && [ "$before" = "$(sum "$D/.naab/baselines.json")" ]; then
    pass OB-06a "the absolute path is refused too"
else fail OB-06a "expected exit 3 through the absolute path (rc=$RC)" "$OUT"; fi

proj OB-06r ', "baselines": {"enabled": true}' 'use file
main {
    let t = file.read(".naab/baselines.json")
    print("LEN=" + string(len(t)))
    print("END")
}'; seed_baselines; run
if ran && grep -q '^LEN=' <<<"$OUT"; then pass OB-06r "CONTROL: reading the baselines file is allowed"
else fail OB-06r "a read of the baselines file was refused (rc=$RC)" "$OUT"; fi

proj OB-06f "" "$WRITE"; seed_baselines; before=$(sum "$D/.naab/baselines.json"); run --governance-check-baselines
if [ "$RC" -eq 3 ] && grep -q 'governance.state_files' <<<"$OUT" && [ "$before" = "$(sum "$D/.naab/baselines.json")" ]; then
    pass OB-06f "only the check flag switches baselines on: the write is still refused"
else fail OB-06f "expected exit 3 with the flag alone (rc=$RC)" "$OUT"; fi

proj OB-06o "" "$WRITE"; seed_baselines; run
if ran && [ "$(cat "$D/.naab/baselines.json")" = '{"entries": {}}' ]; then
    pass OB-06o "CONTROL: with baselines off the path is an ordinary file"
else fail OB-06o "the write was refused with baselines off (rc=$RC)" "$OUT"; fi

# OB-07: a dict input in another key order is the same input. (The dict is
# written with printf: a "}" in a ${VAR/x/y} replacement ends the expansion.)
dict_prog() {
    printf 'main {\n    let d = %s\n    let r = <<python[d]\nd["a"] + d["b"]\n>>\n    print("D=" + r)\n    print("END")\n}\n' "$1"
}
proj OB-07 ', "baselines": {"enabled": true, "level": "hard"}' "$(dict_prog '{"a": 1, "b": 2, "c": 3, "zz": 4, "m": 5}')"
run --governance-record-baselines
first=$(entries); rec_rc=$RC
dict_prog '{"zz": 4, "m": 5, "c": 3, "b": 2, "a": 1}' > "$D/p.naab"
run --governance-check-baselines
if [ "$rec_rc" -eq 0 ] && [ "$first" = 1 ] && ran; then pass OB-07 "a dict built in another key order checks against the same baseline"
else fail OB-07 "expected one entry and a clean check (record rc=$rec_rc, check rc=$RC, entries=$first)" "$OUT"; fi

# OB-08 / OB-08c: a mismatch's two values are shown as a contract clause shows
# one (contractShownValue()): the message is recorded in telemetry and the
# reports, so a secret-shaped output is withheld under no_secrets. Before, it
# was printed in full. The value is assembled here from fragments and lives
# only in this run's temp directory.
VAL_PROG='main {
    let r = <<python
open("val.txt").read().strip()
>>
    print("VAL_LEN=" + string(len(r)))
    print("END")
}'
proj OB-08 ', "baselines": {"enabled": true, "level": "hard"}, "code_quality": {"no_secrets": {"enabled": true}}' "$VAL_PROG"
printf 'plain\n' > "$D/val.txt"
run --governance-record-baselines; rec_rc=$RC
printf 'other\n' > "$D/val.txt"
run --governance-check-baselines
if [ "$rec_rc" -eq 0 ] && [ "$RC" -eq 3 ] && grep -q "expected 'plain', got 'other'" <<<"$OUT"; then
    pass OB-08c "CONTROL: an ordinary changed output is shown in the mismatch message"
else fail OB-08c "expected the mismatch to show plain and other (record rc=$rec_rc, rc=$RC)" "$OUT"; fi
TAIL16="QZZZZ""YYYYXXXXWWW"
printf '%s%s%s\n' "AK" "IA" "$TAIL16" > "$D/val.txt"
run --governance-check-baselines
if [ "$RC" -eq 3 ] && grep -q "expected 'plain', got '<withheld" <<<"$OUT" && ! grep -q "$TAIL16" <<<"$OUT"; then
    pass OB-08 "a secret-shaped output is withheld from the mismatch message"
elif [ "$RC" -eq 3 ] && grep -q 'Baseline mismatch' <<<"$OUT"; then
    fail OB-08 "the mismatch message shows the secret-shaped output" "$(grep -m1 'Baseline mismatch' <<<"$OUT" | sed "s/$TAIL16/<16 chars>/")"
else fail OB-08 "expected a mismatch refusal (rc=$RC)" "$OUT"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
