#!/usr/bin/env bash
# ============================================================
# test_output_contract_level.sh -- an agent output_contract violation is a
# governance refusal at its own level (A241, Bundle 23 PR 1)
#
# THE DEFECT (observed on master 62ed81e8, stub, enforce)
#
# A violation threw a plain std::runtime_error: a NAAb try caught it, no check
# result was recorded (no RuleViolation row, the run ended PASS), the
# on_violation hook it fired by hand always said "hard", and the violating
# turn's transcript entry read contract_result "pass" (written before the
# check threw) with json_valid true for an empty reply. agent.propose() and
# agent.commit() checked no contract at all.
#
# THE FIX
#
# One check, outputContractViolation(), for send, each propose candidate and
# commit; a violation is refused through enforce() at the new
# agents.<name>.output_contract.level (default detect: blocked and catchable,
# as before, and now recorded), and where enforce() returns (advisory, an
# overridden soft, audit mode) the reply is still refused. The hook is
# enforce()'s, with the real level and rule. The transcript records what the
# check found. A propose candidate that breaks the contract is not admissible
# (reason "contract"), and commit refuses it before anything is committed.
#
#   OC-00  CONTROL: a reply that meets the contract is delivered, no refusal
#   OC-01  absent level: an empty reply is refused, catchable, and recorded
#          as a RuleViolation at detect (master: caught, nothing recorded)
#   OC-02  "detect" written out behaves as the absent key
#   OC-03  "hard": exit 3, the refusal is not catchable
#   OC-04  "advisory": recorded as a warning, and the reply is STILL refused
#   OC-05  the violating turn's transcript says fail, names the violation,
#          json_valid false; OC-05c CONTROL: a passing turn says pass
#   OC-06  the hook fires once, with the contract's rule and the real level
#          (hard), not the hand-written "contract_violation"/"hard" plus
#          enforce()'s own
#   OC-07  propose: the candidate that breaks the contract is not admissible
#          (reason contract); the candidate that meets it is (control)
#   OC-08  commit of the breaking candidate is refused and commits nothing;
#          OC-08c CONTROL: committing the valid candidate commits it
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   K1 refuseOutputContract() not called (plain throw only)  -> OC-01, OC-02, OC-03,
#                                                               OC-04, OC-06, OC-08
#   K2 the reply returned where enforce() returns            -> OC-04
#   K3 the transcript always "pass" again                    -> OC-05
#   K4 propose skips the contract                            -> OC-07
#   K5 commit skips the contract                             -> OC-08
#   K6 the hand-written hook put back                        -> OC-06
#   K7 level parsed but ignored (always detect)              -> OC-03, OC-04, OC-06
# On master 62ed81e8: OC-01 through OC-08 red (OC-02 with OC-01);
# OC-00, OC-05c and OC-08c green (observed).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
STUB_PORT=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_oclevel_XXXXXX")
cleanup() { stop_stub 2>/dev/null; rm -rf "$TEST_TMP"; }
trap cleanup EXIT

PASS=0; FAIL=0; UNM=0; SKIPPED=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
skip() { SKIPPED=$((SKIPPED+1)); echo "  SKIP [$1] $2"; }
# OC-06 starts its hook as /bin/sh writing to a /tmp/... log. Under MSYS2
# naab-lang is a native Windows build that starts the hook itself and can open
# neither name (build-windows, 7cc60de6: the log stayed empty), and
# run-all-tests.sh skips test_hooks.sh there for the same reason ("fork/execv
# hook path -- POSIX-only"). So on Windows the arm is skipped, not passed.
IS_WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=1 ;; esac
[ -n "${WINDIR:-}" ] && IS_WINDOWS=1
echo "=== test_output_contract_level.sh ==="
if [ ! -x "$NAAB" ]; then echo "  UNMEASURABLE: naab-lang not built"; exit 1; fi
export FAKE_KEY_OCL="fake-key-oclevel"

# case_run ID FIXTURE LEVEL_JSON PROGRAM [HOOKS_JSON] -> RC OUT, files in $D
case_run() {
    D="$TEST_TMP/$1"; mkdir -p "$D"
    printf '%s\n' "$2" > "$D/fixture.json"
    if ! start_stub "$D/fixture.json" "$D"; then OUT="STUB-FAILED"; RC=99; return; fi
    # Built here, not as ${5:+...} inside the heredoc, which drops the quotes it
    # inserts (CLAUDE.md gotcha); the fixture is validated below either way.
    local hooks_line=""
    [ -n "${5:-}" ] && hooks_line="\"hooks\": $5,"
    cat > "$D/govern.json" <<EOF
{"mode": "enforce", "security": {"sandbox_level": "elevated"},
 "telemetry": {"enabled": true, "output_file": "tele.jsonl",
   "transcript": {"enabled": true, "output_file": "transcript.jsonl"}},
 $hooks_line
 "agents": {"w": {"provider": "gemini", "model": "stub-model",
   "api_base": "http://127.0.0.1:$STUB_PORT", "api_key_env": "FAKE_KEY_OCL",
   "max_tokens": 100, "max_turns": 20, "retry": {"max_attempts": 1},
   "propose_candidates_max": 2,
   "output_contract": {"format": "json", "required_fields": ["a"]$3}}}}
EOF
    python3 -c 'import json,sys; json.load(sys.stdin.buffer)' < "$D/govern.json" || { OUT="BAD-FIXTURE"; RC=98; stop_stub; return; }
    printf '%s\n' "$4" > "$D/t.naab"
    RC=0; OUT=$(cd "$D" && timeout 60s "$NAAB" run t.naab 2>&1) || RC=$?
    stop_stub
}
# violations RULE LEVEL: RuleViolation rows for RULE at LEVEL
violations() {
    [ -f "$D/tele.jsonl" ] || { echo 0; return; }
    python3 -c '
import json, sys
n = 0
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    try: e = json.loads(line)
    except Exception: continue
    if e.get("event_type") == "RuleViolation" and e.get("rule_name") == sys.argv[2] and str(e.get("level", "")).lower() == sys.argv[3]:
        n += 1
print(n)' "$D/tele.jsonl" "$1" "$2"
}
events() {  # grep -c prints 0 AND exits 1 on no match: never `|| echo 0`
    [ -f "$D/tele.jsonl" ] || { echo 0; return; }
    grep -cF "\"event_type\":\"$1\"" "$D/tele.jsonl" || true
}

SEND='use agent
main {
    let h = agent.create("w")
    try {
        let r = agent.send(h, "answer")
        print("DELIVERED=" + string(r.get("content")))
    } catch (e) {
        print("CAUGHT=" + string(e))
    }
    print("AFTER")
}'
GOOD='{"responses": [{"content": "{\"a\": 1}"}]}'
EMPTY='{"responses": [{"content": ""}]}'
RULE="agents.w.output_contract"

# ---- OC-00 control -------------------------------------------------------------
case_run oc00 "$GOOD" "" "$SEND"
if [ "$OUT" = "STUB-FAILED" ] || [ "$OUT" = "BAD-FIXTURE" ]; then
    unm OC-00 "harness did not start ($OUT)"; echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
fi
if [ "$RC" = 0 ] && grep -q '^DELIVERED={"a": 1}' <<<"$OUT" && [ "$(events CONTRACT_VIOLATION)" = 0 ]; then
    pass OC-00 "CONTROL: a reply that meets the contract is delivered"
else
    fail OC-00 "the harness does not deliver a valid reply; nothing below can be read" "rc=$RC $(grep -E 'DELIVERED|CAUGHT|rror' <<<"$OUT" | head -3 | tr '\n' ' ')"
    echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
fi
OC00_TRANSCRIPT="$D/transcript.jsonl"

# ---- OC-01 / OC-02 detect (absent and written) ------------------------------------
for arm in absent written; do
    if [ $arm = absent ]; then L=""; else L=', "level": "detect"'; fi
    case_run oc01$arm "$EMPTY" "$L" "$SEND"
    n=$(violations "$RULE" detect)
    if [ "$RC" = 0 ] && grep -q 'CAUGHT=.*output contract violation' <<<"$OUT" && grep -q '^AFTER' <<<"$OUT" && \
       ! grep -q '^DELIVERED' <<<"$OUT" && [ "$n" -ge 1 ]; then
        r="pass"
    else r="fail"; fi
    if [ $arm = absent ]; then
        [ $r = pass ] && pass OC-01 "absent level: refused, catchable, recorded as a RuleViolation at detect ($n)" \
                      || fail OC-01 "absent level" "rc=$RC rv=$n $(grep -E 'CAUGHT|DELIVERED' <<<"$OUT" | cut -c1-120 | head -2 | tr '\n' ' ')"
        OC01_TRANSCRIPT="$D/transcript.jsonl"
    else
        [ $r = pass ] && pass OC-02 "\"detect\" written out behaves as the absent key" \
                      || fail OC-02 "\"detect\" differs from the default" "rc=$RC rv=$n"
    fi
done

# ---- OC-03 hard ------------------------------------------------------------------------
case_run oc03 "$EMPTY" ', "level": "hard"' "$SEND"
n=$(violations "$RULE" hard)
if [ "$RC" = 3 ] && ! grep -q '^CAUGHT' <<<"$OUT" && ! grep -q '^AFTER' <<<"$OUT" && [ "$n" -ge 1 ]; then
    pass OC-03 "\"hard\": exit 3, not catchable, recorded"
else fail OC-03 "\"hard\" was not a hard block" "rc=$RC rv=$n $(grep -E 'CAUGHT|AFTER' <<<"$OUT" | cut -c1-100 | head -2 | tr '\n' ' ')"; fi

# ---- OC-04 advisory: recorded, and the reply still refused ---------------------------------
case_run oc04 "$EMPTY" ', "level": "advisory"' "$SEND"
n=$(violations "$RULE" advisory)
if [ "$RC" = 0 ] && grep -q 'CAUGHT=.*output contract violation' <<<"$OUT" && ! grep -q '^DELIVERED' <<<"$OUT" && [ "$n" -ge 1 ]; then
    pass OC-04 "\"advisory\": recorded, and the reply is still refused"
else fail OC-04 "advisory either returned the reply or recorded nothing" "rc=$RC rv=$n $(grep -E 'CAUGHT|DELIVERED' <<<"$OUT" | cut -c1-100 | head -2 | tr '\n' ' ')"; fi

# ---- OC-05 transcript ---------------------------------------------------------------------
read_cc() { python3 -c '
import json, sys
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    e = json.loads(line)
    cc = e.get("contract_check")
    if cc is not None:
        print(cc.get("contract_result"), cc.get("json_valid"), "named" if cc.get("contract_violation") else "-")' "$1" 2>/dev/null; }
V=$(read_cc "$OC01_TRANSCRIPT"); C=$(read_cc "$OC00_TRANSCRIPT")
if grep -qx "fail False named" <<<"$V"; then pass OC-05 "the violating turn's transcript says fail, names it, json_valid false"
else fail OC-05 "the violating turn's transcript misreports the check" "$V"; fi
if grep -qx "pass True -" <<<"$C"; then pass OC-05c "CONTROL: a passing turn's transcript says pass"
else fail OC-05c "a passing turn's transcript is wrong" "$C"; fi

# ---- OC-06 the hook: once, the contract's rule, the real level -----------------------------
if [ "$IS_WINDOWS" -eq 1 ]; then
    skip OC-06 "the hook's spawn path is POSIX-only here (UNMEASURABLE on Windows; see the note above)"
else
    HOOKS="{\"on_violation\": {\"command\": \"/bin/sh\", \"args\": [\"-c\", \"echo \${rule_name}:\${level} >> $TEST_TMP/oc06_hook.log\"], \"timeout\": 3}}"
    rm -f "$TEST_TMP/oc06_hook.log"
    case_run oc06 "$EMPTY" ', "level": "hard"' "$SEND" "$HOOKS"
    H=$(cat "$TEST_TMP/oc06_hook.log" 2>/dev/null)
    if [ "$RC" = 3 ] && [ "$H" = "$RULE:hard" ]; then pass OC-06 "the hook fired once: $H"
    else fail OC-06 "the hook fired wrong" "rc=$RC log=[$(tr '\n' '|' <<<"$H")]"; fi
fi

# ---- OC-07 / OC-08 propose and commit ---------------------------------------------------
PROPOSE='{"responses": [{"content": "{}"}, {"content": "{\"a\": 2}"}]}'
commit_prog() { cat <<EOF
use agent
main {
    let h = agent.create("w")
    let p = agent.propose(h, "answer", 2)
    let cs = p.get("candidates")
    print("C0=" + string(cs[0].get("admissibility").get("admissible")) + ":" + string(cs[0].get("admissibility").get("reason")))
    print("C1=" + string(cs[1].get("admissibility").get("admissible")))
    try {
        agent.commit(h, cs[$1])
        print("COMMITTED")
    } catch (e) {
        print("CAUGHT=" + string(e))
    }
    print("HIST=" + string(len(agent.messages(h))))
}
EOF
}
case_run oc07 "$PROPOSE" "" "$(commit_prog 0)"
if grep -q '^C0=false:contract' <<<"$OUT" && grep -q '^C1=true' <<<"$OUT"; then
    pass OC-07 "propose: the breaking candidate is not admissible (contract), the valid one is"
else fail OC-07 "propose did not judge the candidates by the contract" "$(grep -E '^C[01]=|rror' <<<"$OUT" | head -3 | tr '\n' ' ')"; fi
if grep -q 'CAUGHT=.*output contract violation' <<<"$OUT" && ! grep -q '^COMMITTED' <<<"$OUT" && \
   grep -q '^HIST=0' <<<"$OUT" && [ "$(violations "$RULE" detect)" -ge 1 ]; then
    pass OC-08 "commit of the breaking candidate is refused and commits nothing"
else fail OC-08 "the breaking candidate was committed" "$(grep -E 'COMMITTED|CAUGHT|HIST' <<<"$OUT" | cut -c1-100 | head -3 | tr '\n' ' ')"; fi
case_run oc08c "$PROPOSE" "" "$(commit_prog 1)"
if grep -q '^COMMITTED' <<<"$OUT" && grep -q '^HIST=2' <<<"$OUT"; then
    pass OC-08c "CONTROL: committing the valid candidate commits it"
else fail OC-08c "the valid candidate was not committed" "$(grep -E 'COMMITTED|CAUGHT|HIST|rror' <<<"$OUT" | cut -c1-120 | head -3 | tr '\n' ' ')"; fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable, $SKIPPED skipped"
[ "$FAIL" -eq 0 ] && [ "$UNM" -eq 0 ]
