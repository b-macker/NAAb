#!/usr/bin/env bash
# ============================================================
# test_limit_notice_once.sh -- the engine-limit notices (CONTRA-013/015) are
# shown in full once per project, then as one line (Bundle 22 PR 4)
#
# CONTRA-013 and CONTRA-015 say what the OS confinement cannot reach in this
# project. They do not change from run to run, and on a clean run of a fresh
# `naab-lang init` project they were 21 of 33 lines (observed 2026-12-11).
# naab-lang run now holds them while the config loads and prints them once the
# run history is read: in full when this project has not seen this text, as one
# line when it has. Display only: the check result, telemetry, the reports and
# the summary's warning line keep every occurrence.
#
#   LN-00  CONTROL: the first run of a fresh init project prints both in full
#   LN-01  the second run prints each as one line, naming the limit
#   LN-01s the summary still lists both warnings on every run
#   LN-01t telemetry records both check results in both runs
#   LN-02  history.enabled false: the second run prints them in full again (the
#          shortening is the history's doing, not a cap on the message)
#   LN-03  the same rule with another text is a new item, shown in full: a run
#          with Landlock removed (tools/oscage/no_landlock.py) gets CONTRA-013's
#          unconfined text, in full, between two confined runs; the confined
#          text stays one line on the third (UNMEASURABLE without Landlock or
#          the wrapper)
#   LN-04  without telemetry (a hand-written config), the private history log
#          remembers it the same way
#   LN-05  a run refused before the history is read (A239, a key variable not
#          set under enforce) still prints the held notices in full; LN-05c
#          CONTROL: the same config without the key setting fires the notice
#   LN-06  the line does not renew the record: the full text returns on the
#          thirteenth run (in full on runs 1 and 13, the line on 2-12)
#   LN-07  naab-gov lint is not held: its notices print in full on every call
#
# Kill table (each applied alone, naab-lang and naab-gov rebuilt, this suite
# run; observed 2026-12-11):
#   N-M1  no hold (holdEngineLimitNotices never set)      -> LN-01 LN-03 LN-04 LN-06 red
#   N-M2  the line renews the record (noteHelpShown on
#         the one-line path)                              -> LN-06 red
#   N-M3  the item is the rule alone, not the text's hash -> LN-03 red
#   N-M4  no flush before the A239 exit                   -> LN-05 red
#   N-M5  the summary's warning lines dropped with the
#         held text (results not recorded)                -> (not applied: the
#         hold sits after the result is recorded; LN-01s/LN-01t pin it)
#
# The full-text marker (FULL13) changed after build-windows (1d010370): the
# Landlock full text holds both the old and the new marker and the one line
# neither, so on Linux every arm's verdict under each mutant above is the same
# (traced, not re-run). Without Landlock (naab-lang and naab-gov run through
# tools/oscage/no_landlock.py) the old marker turned LN-00 LN-02 LN-05c LN-05
# LN-06 red and the new one passes every arm but LN-03 (observed).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="$(dirname "$NAAB")/naab-gov"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/landlock.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_limitnote_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
has()  { grep -qF -- "$2" <<<"$1"; }

echo "=== test_limit_notice_once.sh ==="
if [ ! -x "$NAAB" ] || [ ! -x "$GOV" ]; then
    echo "  UNMEASURABLE: naab-lang or naab-gov not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

# Both full texts of CONTRA-013 (with Landlock, and without it: macOS, Windows,
# an older kernel) say this, and the one line does not. The first version took
# 'What remains outside them', which only the Landlock text says, and on
# build-windows read every full notice as shortened (6 arms red, 1d010370).
FULL13="path rules are enforced inside NAAb's standard library"
LINE13='WARNING contradiction.CONTRA-013 [ADVISORY]: capabilities.filesystem path rules do not reach'
LINE15='WARNING contradiction.CONTRA-015 [ADVISORY]: a capability this config switches off'
HEAD15='[governance] WARNING contradiction.CONTRA-015'
PROG='main {
  print("ran-ok")
}'

# run DIR N: run ok.naab in DIR, output in DIR/oN.txt, rc in DIR/rcN
run() { (cd "$1" && "$NAAB" run ok.naab > "o$2.txt" 2>&1; echo $? > "rc$2"); }
out() { cat "$1/o$2.txt"; }
full15() { grep -q 'Governance warning' <<<"$(grep -A1 -F "$HEAD15" "$1/o$2.txt")"; }

init_project() {
    mkdir -p "$1" && (cd "$1" && "$NAAB" init --governance-preset standard >/dev/null 2>&1)
    printf '%s\n' "$PROG" > "$1/ok.naab"
}

# ---- LN-00 .. LN-01t: a fresh init project ---------------------------------------------
P="$TEST_TMP/p"; init_project "$P"
run "$P" 1; run "$P" 2
O1=$(out "$P" 1); O2=$(out "$P" 2)
if [ "$(cat "$P/rc1")" = 0 ] && has "$O1" "ran-ok" && has "$O1" "$FULL13" && full15 "$P" 1; then
    pass LN-00 "CONTROL: the first run prints both notices in full (and the program ran)"
else
    fail LN-00 "the first run did not print both in full, or did not run" "rc=$(cat "$P/rc1")"
fi
if [ "$(cat "$P/rc2")" = 0 ] && has "$O2" "ran-ok" && has "$O2" "$LINE13" && has "$O2" "$LINE15" \
   && ! has "$O2" "$FULL13" && ! full15 "$P" 2; then
    pass LN-01 "the second run prints each as one line, naming the limit"
else
    fail LN-01 "the second run did not shorten them" "$(grep -m3 -F CONTRA <<<"$O2")"
fi
if has "$O1" "⚠ contradiction.CONTRA-013" && has "$O2" "⚠ contradiction.CONTRA-013" \
   && has "$O2" "⚠ contradiction.CONTRA-015"; then
    pass LN-01s "the summary still lists both warnings on every run"
else
    fail LN-01s "a summary warning line went missing"
fi
TEL="$P/telemetry.jsonl"
if [ -f "$TEL" ]; then
    n=$(python3 -I -c '
import json, sys
runs = {}
for l in open(sys.argv[1], encoding="utf-8", errors="replace"):
    try: e = json.loads(l)
    except Exception: continue
    if str(e.get("rule") or e.get("rule_name") or "").startswith("contradiction.CONTRA-01"):
        runs.setdefault(e.get("run_id"), set()).add(e.get("rule") or e.get("rule_name"))
print(sum(1 for v in runs.values() if len(v) == 2))' "$TEL" 2>/dev/null)
    if [ "${n:-0}" -ge 2 ]; then
        pass LN-01t "telemetry records both check results in both runs ($n runs)"
    else
        fail LN-01t "telemetry lost a notice's check result" "runs with both: ${n:-?}"
    fi
else
    unm LN-01t "init wrote no telemetry.jsonl here"
fi

# ---- LN-02: history off -------------------------------------------------------------------
Q="$TEST_TMP/q"; init_project "$Q"
python3 -I -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["history"]={"enabled": False}; json.dump(d,open(p,"w"),indent=1)' "$Q/govern.json"
run "$Q" 1; run "$Q" 2
if has "$(out "$Q" 2)" "$FULL13" && has "$(out "$Q" 2)" "ran-ok"; then
    pass LN-02 "history.enabled false: the second run prints them in full again"
else
    fail LN-02 "the notice shortened without a history" "rc=$(cat "$Q/rc2")"
fi

# ---- LN-03: the same rule, another text --------------------------------------------------
R="$TEST_TMP/r"; init_project "$R"
if [ -z "$(ll_abi "$NAAB")" ] || ! ll_control_usable "$NAAB"; then
    unm LN-03 "Landlock or tools/oscage/no_landlock.py is not usable here -- the text cannot be varied"
else
    run "$R" 1
    (cd "$R" && python3 "$LL_NOLL" "$NAAB" run ok.naab > o2.txt 2>&1; echo $? > rc2)
    run "$R" 3
    O2=$(out "$R" 2); O3=$(out "$R" 3)
    if has "$(out "$R" 1)" "$FULL13" && grep -q 'No operating-system confinement' <<<"$(grep -A1 -F '[governance] WARNING contradiction.CONTRA-013' "$R/o2.txt")" \
       && has "$O3" "$LINE13" && ! has "$O3" "$FULL13"; then
        pass LN-03 "another text of the same rule is shown in full; the text seen before stays one line"
    else
        fail LN-03 "a changed text was shortened, or the unchanged one was not" "$(grep -m2 -F CONTRA-013 "$R/o2.txt")"
    fi
fi

# ---- LN-04: no telemetry (the private log) ------------------------------------------------
HAND_CAPS='"capabilities": {"filesystem": {"mode": "read", "blocked_paths": ["secret.txt"]}, "shell": {"enabled": true}}'
S="$TEST_TMP/s"; mkdir -p "$S"
printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, %s}\n' "$HAND_CAPS" > "$S/govern.json"
printf '%s\n' "$PROG" > "$S/ok.naab"
run "$S" 1; run "$S" 2
if ! has "$(out "$S" 1)" "$FULL13"; then
    unm LN-04 "CONTRA-013 did not fire under the hand-written config"
elif has "$(out "$S" 2)" "$LINE13" && ! has "$(out "$S" 2)" "$FULL13" && [ -s "$S/.naab_cache/history.jsonl" ]; then
    pass LN-04 "without telemetry the private history log remembers the notice"
else
    fail LN-04 "the private log did not shorten it" "log=$([ -s "$S/.naab_cache/history.jsonl" ] && echo yes || echo no)"
fi

# ---- LN-05: refused before the history is read (A239) --------------------------------------
T="$TEST_TMP/t"; mkdir -p "$T" "$T/c"
printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, %s,\n "telemetry": {"enabled": true, "output_file": "telemetry.jsonl", "tamper_evidence": {"enabled": true, "hmac_key_env": "NAAB_LN_UNSET_KEY"}}}\n' "$HAND_CAPS" > "$T/govern.json"
printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, %s,\n "telemetry": {"enabled": true, "output_file": "telemetry.jsonl"}}\n' "$HAND_CAPS" > "$T/c/govern.json"
printf '%s\n' "$PROG" > "$T/ok.naab"; printf '%s\n' "$PROG" > "$T/c/ok.naab"
(cd "$T" && env -u NAAB_LN_UNSET_KEY "$NAAB" run ok.naab > o1.txt 2>&1; echo $? > rc1)
(cd "$T/c" && "$NAAB" run ok.naab > o1.txt 2>&1; echo $? > rc1)
if [ "$(cat "$T/c/rc1")" = 0 ] && has "$(out "$T/c" 1)" "$FULL13" && has "$(out "$T/c" 1)" "ran-ok"; then
    pass LN-05c "CONTROL: the same config without the key setting runs and prints the notice"
else
    fail LN-05c "the control config did not fire the notice -- LN-05 measures nothing" "rc=$(cat "$T/c/rc1")"
fi
O=$(out "$T" 1)
if [ "$(cat "$T/rc1")" = 4 ] && has "$O" "keyed evidence" && has "$O" "$FULL13" && ! has "$O" "ran-ok"; then
    pass LN-05 "a run refused before the history is read still prints the notices in full"
elif [ "$(cat "$T/rc1")" != 4 ]; then
    unm LN-05 "the A239 refusal did not happen (rc=$(cat "$T/rc1")) -- nothing to measure"
else
    fail LN-05 "the held notices were lost at the early exit" "$(grep -m2 -F CONTRA <<<"$O")"
fi

# ---- LN-06: the reminder --------------------------------------------------------------------
U="$TEST_TMP/u"; init_project "$U"
seq_marks=""
for i in $(seq 1 14); do
    run "$U" "$i"
    if has "$(out "$U" "$i")" "$FULL13"; then seq_marks="$seq_marks F"; else seq_marks="$seq_marks l"; fi
done
if [ "$seq_marks" = " F l l l l l l l l l l l F l" ]; then
    pass LN-06 "the full text returns on the thirteenth run (runs 1-14:$seq_marks)"
else
    fail LN-06 "unexpected pattern" "runs 1-14:$seq_marks"
fi

# ---- LN-07: naab-gov lint is not held -------------------------------------------------------
L1=$(cd "$P" && "$GOV" lint ok.naab 2>&1); L2=$(cd "$P" && "$GOV" lint ok.naab 2>&1)
if has "$L1" "$FULL13" && has "$L2" "$FULL13"; then
    pass LN-07 "naab-gov lint prints the notices in full on every call"
elif ! has "$L1" "CONTRA-013"; then
    unm LN-07 "naab-gov lint printed no CONTRA-013 here"
else
    fail LN-07 "lint shortened a notice it never holds"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
