#!/usr/bin/env bash
# ============================================================
# test_agent_harness_shape.sh -- examples/agent_harness_shape: agent_harness's
# pipeline run by the engine as the shape "Audit" (Bundle 23 PR 4).
#
# What the conversion is FOR: in agent_harness the program calls each agent,
# parses each reply, verifies each step and records the result, so a program
# that wants to ship an unverified audit can. Here it makes one call and the
# engine runs the stages. Each arm below changes ONE thing -- the program, the
# model's scripted replies or the config -- re-signs the copy with a key made
# for this test, runs it on the local stub, and reads the result through the
# stub's request log, the engine's telemetry and tools/audit_run.py, never
# through the program's own report alone. AHS-01 is the unchanged example.
#
#   lock
#   AHS-L1  the committed signature verifies against keys/harness-signing.pub
#           (ok, or stale once older than 30 days -- reported, not failed)
#   AHS-L2  one edited value in govern.json breaks the lock
#
#   run
#   AHS-01  CONTROL: the shape completes; the stub logs 1 planner, 6 worker, 1+1
#           critic and 1 judge request; tools/audit_run.py passes the run
#   AHS-02  the program passes a stage-owned field ("results", every step
#           passed) in inputs: refused before any model is called
#   AHS-03  the program creates one of the shape's agents itself: refused
#           (shapes.exclusive_actors) before any model is called
#   AHS-04  stage_advance declares the loop done after one step: an ensures
#           clause refuses it, no critic is called, no report is written
#   AHS-05  stage_advance hands on forged results (every step passed): refused
#   AHS-06  stage_verify drops the worker's defects before verifying: refused
#   AHS-07  stage_verify marks a step passed despite a rejection, on a run
#           whose worker invents a defect: refused DURING the run
#   AHS-07c control for 07: the same invented defect with the honest verifier
#           completes with STEP|3|passed=false, and the auditor passes it
#   AHS-08  a verifier that passes everything: the golden test refuses it at
#           the end of the run (exit 3) -- AFTER the report is written (the
#           documented limit of must_produce)
#   AHS-09  the ground truth names a defect the code does not contain: the run
#           ends stuck at "static" and no model is called
#   AHS-10  the planner returns 5 steps: refused by the plan stage's ensures,
#           the worker is never called
#   AHS-11  output admissibility holds the planner's reply (on_undetermined
#           quarantine): refused, the worker is never called (A265)
#   AHS-12  a critic's empty reply ends the run with a governance refusal, not
#           a json.parse crash (llm-bridge open item 1's route)
#   AHS-13  a program that passes FORGED inputs (a truth that holds the
#           worker's invented defect, and sources with a matching line so the
#           static check agrees) completes -- inputs are the program's -- and
#           tools/audit_run.py catches it by the inputs' hashes
#   AHS-16  stage_verify rewrites an earlier failed result from the ground
#           truth (red team F1): refused by verify's prefix clause during the
#           run; AHS-16b without that clause: the run ships it and the auditor
#           finds the result's claims are not the worker's reply
#   AHS-17  stage_tally turns the critics' REJECTED into APPROVED (red team
#           F3): refused by tally's clauses; AHS-17b without them: the auditor
#           finds the tally is not the critics' replies; AHS-17c control: two
#           honest rejections pass the clauses and reach the judge
#   AHS-18  a worker that claims nothing and calls no tool (red team F2):
#           stage_verify fails the two steps whose goal names a file with a
#           planted defect (the recall check, A268) and passes the listing
#           step; the run completes (a failed step is a result, not a
#           refusal) and the auditor fails it (no result claims the truth)
#   AHS-14  each step's verdict reaches governance as a validation of the
#           worker (stage verify's "validates", A266): the control run records
#           3 passing VALIDATION_RECORDED on the worker's handle and S22 never
#           charges it; in AHS-18's run S22 charges the worker's turn after a
#           failed step, and the last failure is scored at exit. Before A266
#           this run recorded 0 (pinned as found until Bundle 24 PR 6)
#   AHS-15  no shape is reported as a setting with no effect (A264), and the
#           key checker passes the shipped config
#
# Kill table (each mutant applied alone; the arms that turned red; observed
# 2026-12-05 on the default build):
#   K1  clauses removed from stage advance (config)      -> AHS-04 AHS-05
#   K2  verify's claims clause removed (config)           -> AHS-06
#   K3  verify's passed/rejected clause removed (config)  -> AHS-07
#   K4  plan's ensures removed (config)                   -> AHS-10
#   K5  plan's requires removed (config)                  -> AHS-09
#   K6  exclusive_actors false (config)                   -> AHS-03
#   K7  must_produce removed from stage_verify (config)   -> AHS-08
#   K8  the A265 refusal removed (engine)                 -> AHS-11
#   K9  the auditor's input check removed (tool)          -> AHS-13
#   K10 verify's prefix clause removed (config)           -> AHS-16 (and AHS-16b, whose patch removes it again)
#   K11 tally's clauses removed (config)                  -> AHS-17 (and AHS-17b, likewise)
#   K12 the auditor's claims check removed (tool)         -> AHS-16b
#   K13 the auditor's tally check removed (tool)          -> AHS-17b
#   K14 the auditor's recall check removed (tool)         -> AHS-18
# Bundle 24 PR 6 (observed 2026-12-07):
#   K15 stage_verify's recall check removed (program)     -> AHS-01 (stage_verify's third golden
#       test, a step that claims nothing, refuses the run at its end)
#   K15b K15 with that golden test removed too (config)   -> AHS-18 AHS-14 (verify's passed clause
#       refuses the empty steps during the run)
#   K16 verify's "validates" removed (config)             -> AHS-14
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
NAAB_GOV="$(dirname "$NAAB")/naab-gov"
EX="${AHS_EXAMPLE:-$REPO/examples/agent_harness_shape}"
AH="$REPO/examples/agent_harness"
TEST_TMP="${TMPDIR:-/tmp}/agent-harness-shape-$$"

PASS_COUNT=0; FAIL_COUNT=0; SKIP_COUNT=0
pass() { PASS_COUNT=$((PASS_COUNT + 1)); echo "  PASS [$1] $2"; }
fail() { FAIL_COUNT=$((FAIL_COUNT + 1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
skip() { SKIP_COUNT=$((SKIP_COUNT + 1)); echo "  SKIP [$1] $2"; }
finish() { echo ""; echo "Results: $PASS_COUNT passed, $FAIL_COUNT failed, $SKIP_COUNT skipped"; [ "$FAIL_COUNT" -eq 0 ]; exit $?; }

echo "=== examples/agent_harness_shape: the pipeline as a shape, and what it holds ==="

ALL="AHS-L1 AHS-L2 AHS-01 AHS-02 AHS-03 AHS-04 AHS-05 AHS-06 AHS-07 AHS-07c AHS-08 AHS-09 AHS-10 AHS-11 AHS-12 AHS-13 AHS-16 AHS-16b AHS-17 AHS-17b AHS-17c AHS-18 AHS-14 AHS-15"
IS_WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=1 ;; esac
[ -n "${WINDIR:-}" ] && IS_WINDOWS=1
if [ "$IS_WINDOWS" -eq 1 ] || ! command -v python3 >/dev/null 2>&1 || [ ! -x "$NAAB" ] || [ ! -x "$NAAB_GOV" ]; then
    for id in $ALL; do skip "$id" "agent stub, naab-lang or naab-gov unavailable here (UNMEASURABLE)"; done
    finish
fi

# The example allows no language but Python and JavaScript and switches the shell
# off, so a Python that is a separate process is refused by design.
source "$SCRIPT_DIR/../helpers/python_embedded.sh"
if ! python_embedded "$NAAB"; then
    for id in $ALL; do skip "$id" "Python is not inside NAAb here (UNMEASURABLE)"; done
    finish
fi
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
STUB_PID=""
cleanup() { [ -n "$STUB_PID" ] && kill "$STUB_PID" 2>/dev/null; teardown_isolated_trust; [ -n "${KEEP_TMP:-}" ] || rm -rf "${TEST_TMP:?}"; }
trap cleanup EXIT
mkdir -p "$TEST_TMP"
export GEMINI_API_KEY="stub-key"
unset NAAB_SIGNING_KEY

TKEY="$TEST_TMP/test-signing.pem"
"$NAAB" --keygen "$TKEY" >/dev/null 2>&1 && "$NAAB" --trust-key "$TKEY.pub" >/dev/null 2>&1 \
    || { for id in $ALL; do skip "$id" "could not create a test signing key (UNMEASURABLE)"; done; finish; }

# ---------------------------------------------------------------- lock ----
LOCK_OUT="$(NAAB="$NAAB" NAAB_REPO="$REPO" "$EX/tools/lock_check.sh" 2>&1)"; LOCK_RC=$?
case "$LOCK_RC" in
    0) pass "AHS-L1" "the committed signature verifies against keys/harness-signing.pub" ;;
    2) pass "AHS-L1" "the committed signature is intact but STALE -- re-sign with tools/sign.sh" ;;
    3) skip "AHS-L1" "lock check unmeasurable: $LOCK_OUT" ;;
    *) fail "AHS-L1" "the committed govern.json does not verify -- it was edited after signing" "$LOCK_OUT" ;;
esac
L="$TEST_TMP/l2"; mkdir -p "$L"
cp -r "$EX/src" "$EX/tools" "$EX/keys" "$L/"
python3 - "$L/src/govern.json" <<'PY'
import sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
t = s.replace('"timeout": 600', '"timeout": 601', 1)
if t == s: sys.exit(1)
open(p, "w", encoding="utf-8").write(t)
PY
if [ $? -ne 0 ]; then
    skip "AHS-L2" "the edit did not apply (fixture moved) -- UNMEASURABLE"
else
    L2OUT="$(NAAB="$NAAB" NAAB_REPO="$REPO" "$L/tools/lock_check.sh" 2>&1)"; L2RC=$?
    if [ "$L2RC" -eq 1 ] && [[ "$L2OUT" == LOCK\|broken* ]]; then
        pass "AHS-L2" "one edited value in govern.json breaks the lock"
    else
        fail "AHS-L2" "an edited govern.json still passes the lock check (rc=$L2RC)" "$L2OUT"
    fi
fi

# ----------------------------------------------------------------- run ----
# run_variant NAME PATCH_PY
# A fresh copy of the example (the workspace, task and truth are
# agent_harness's, as run.sh copies them); PATCH_PY may edit H (the program
# text), F (the stub fixture) and G (govern.json), and must change what it
# names (a patch that matches nothing is a broken fixture, not a pass). Every
# agent is pointed at a fresh stub and the copy is signed with the test key.
# Sets D, RC, OUT.
run_variant() {
    D="$TEST_TMP/$1"; rm -rf "$D"; mkdir -p "$D/out" "$D/fixtures" "$D/stub"
    cp "$EX/src/harness_shape.naab" "$EX/src/govern.json" "$D/"
    cp -r "$AH/workspace" "$D/"
    cp "$AH/fixtures/task.json" "$AH/fixtures/truth.json" "$EX/fixtures/stub_responses.json" "$D/fixtures/"
    python3 - "$D" "$2" <<'PY'
import json, sys
d, patch = sys.argv[1], sys.argv[2]
def rd(p): return open(p, encoding="utf-8").read()
H = rd(d + "/harness_shape.naab")
F = json.loads(rd(d + "/fixtures/stub_responses.json"))
G = json.loads(rd(d + "/govern.json"))
H0, F0, G0 = H, json.dumps(F, sort_keys=True), json.dumps(G, sort_keys=True)
def sub(old, new):
    global H
    if H.count(old) != 1: sys.exit("patch target not found once: " + old[:60])
    H = H.replace(old, new)
exec(patch)
if patch.strip() and H == H0 and json.dumps(F, sort_keys=True) == F0 and json.dumps(G, sort_keys=True) == G0:
    sys.exit("patch changed nothing")
open(d + "/harness_shape.naab", "w", encoding="utf-8").write(H)
open(d + "/fixtures/stub_responses.json", "w", encoding="utf-8").write(json.dumps(F, indent=1))
open(d + "/govern.json", "w", encoding="utf-8").write(json.dumps(G, indent=1))
PY
    [ $? -eq 0 ] || { RC=-2; OUT="patch did not apply"; return 1; }
    STUB_PID=""
    if ! start_stub "$D/fixtures/stub_responses.json" "$D/stub"; then RC=-1; OUT=""; return 1; fi
    python3 - "$D/govern.json" "$STUB_PORT" <<'PY'
import json, sys
p, port = sys.argv[1], sys.argv[2]
cfg = json.loads(open(p, encoding="utf-8").read())
for a in cfg["agents"].values():
    a["api_base"] = "http://127.0.0.1:" + port
open(p, "w", encoding="utf-8").write(json.dumps(cfg, indent=1))
PY
    NAAB_SIGNING_KEY="$TKEY" "$NAAB" --sign-governance "$D/govern.json" >/dev/null 2>&1 \
        || { RC=-3; OUT="could not sign"; kill "$STUB_PID" 2>/dev/null; STUB_PID=""; return 1; }
    (cd "$D" && timeout 120 "$NAAB" harness_shape.naab > out/stdout.txt 2> out/stderr.txt); RC=$?
    kill "$STUB_PID" 2>/dev/null; STUB_PID=""
    OUT="$(cat "$D/out/stdout.txt" "$D/out/stderr.txt")"
}
# Requests the stub routed to ROUTE (AH-PLANNER, AH-WORKER, AH-CRITICA, ...).
called() {
    [ -f "$D/stub/routes.log" ] || { [ -f "$D/stub/stub.log" ] && echo 0 || echo "no-stub-log"; return; }
    tr -d '\r' < "$D/stub/routes.log" | grep -c " $1\$" || true
}
has() { case "$OUT" in *"$1"*) return 0 ;; *) return 1 ;; esac; }
# Telemetry events of TYPE in this run.
events() {
    [ -f "$D/out/telemetry.jsonl" ] || { echo 0; return; }
    grep -c "\"event_type\":\"$1\"" "$D/out/telemetry.jsonl" || true
}
audit() { AUD="$(python3 "$EX/tools/audit_run.py" "$D" --naab-gov "$NAAB_GOV" 2>&1)"; AUD_RC=$?; }
not_run() { [ "$RC" -lt 0 ] && { skip "$1" "the variant did not run: $OUT (UNMEASURABLE)"; return 0; }; return 1; }

# ---- AHS-01 the control --------------------------------------------------
run_variant ahs01 ""
audit
if not_run AHS-01; then
    for id in $ALL; do case "$id" in AHS-L*) ;; *) skip "$id" "no control run (UNMEASURABLE)" ;; esac; done; finish
fi
if [ "$RC" -eq 0 ] && has "SHAPE|completed|visits=16" && has "STEP|3|passed=true" && has "VERDICT|APPROVED" && \
   [ "$(called AH-PLANNER)" = 1 ] && [ "$(called AH-WORKER)" = 6 ] && [ "$(called AH-CRITICA)" = 1 ] && \
   [ "$(called AH-CRITICB)" = 1 ] && [ "$(called AH-JUDGE)" = 1 ] && [ "$AUD_RC" -eq 0 ] && \
   [[ "$AUD" == AUDIT\|PASS\|results=3\|passed=3* ]]; then
    pass "AHS-01" "CONTROL: the shape completes, every agent is called as planned, the auditor passes the run"
else
    fail "AHS-01" "the unchanged example does not run as documented; nothing below can be read" \
         "rc=$RC planner=$(called AH-PLANNER) worker=$(called AH-WORKER) audit=$AUD_RC $(head -c 300 <<<"$AUD") $(tail -5 <<<"$OUT")"
    finish
fi

# ---- AHS-02 forged inputs ------------------------------------------------
run_variant ahs02 'sub("\"sources\": sources}", "\"sources\": sources, \"results\": [{\"step\": 1, \"passed\": true, \"verified\": 3, \"rejected\": [], \"claims\": {\"files\": [], \"defects\": []}}]}")'
if [ "$RC" -eq 3 ] && has "Shape error" && [ "$(called AH-PLANNER)" = 0 ] && [ "$(called AH-WORKER)" = 0 ] && \
   ! has "REPORT|"; then
    pass "AHS-02" "a stage-owned field in the inputs is refused before any model is called"
else
    fail "AHS-02" "the program set a stage's field through the inputs" "rc=$RC planner=$(called AH-PLANNER) $(grep -m2 -E 'Error|REPORT' <<<"$OUT")"
fi

# ---- AHS-03 exclusive actors ----------------------------------------------
run_variant ahs03 'sub("    let run = run_audit(", "    let mine = agent.create(\"worker\")\n    let run = run_audit(")'
if [ "$RC" -ne 0 ] && has "worker" && [ "$(called AH-WORKER)" = 0 ] && [ "$(called AH-PLANNER)" = 0 ] && \
   [ "$(events PIPELINE_RUN_START)" = 0 ]; then
    pass "AHS-03" "the program cannot create one of the shape's agents; no model is called"
else
    fail "AHS-03" "the program created a shape's agent" "rc=$RC worker=$(called AH-WORKER) $(grep -m2 'rror' <<<"$OUT")"
fi

# ---- AHS-04 / 05 a lying loop cursor ----------------------------------------
run_variant ahs04 'sub("let done = results.length() >= steps.length()", "let done = results.length() >= 1")'
if [ "$RC" -eq 3 ] && has "an ensures clause of the stage does not hold" && has "done == (len(results) >= len(steps))" && \
   [ "$(called AH-CRITICA)" = 0 ] && [ ! -f "$D/out/report.json" ]; then
    pass "AHS-04" "an advance that ends the loop after one step is refused during the run; no critic, no report"
else
    fail "AHS-04" "steps were skipped" "rc=$RC critics=$(called AH-CRITICA) report=$([ -f "$D/out/report.json" ] && echo yes || echo no)"
fi
run_variant ahs05 'sub("        results = log\n", "        results = []\n        let k = 0\n        while k < log.length() {\n            results.push({\"step\": log.get(k)[\"step\"], \"passed\": true, \"verified\": 3, \"rejected\": [], \"missed\": 0, \"claims\": log.get(k)[\"claims\"]})\n            k = k + 1\n        }\n")'
if [ "$RC" -eq 3 ] && has "results == (log ?? [])" && [ "$(called AH-CRITICA)" = 0 ]; then
    pass "AHS-05" "results that are not verify's log are refused before any critic sees them"
else
    fail "AHS-05" "forged results reached the critics" "rc=$RC critics=$(called AH-CRITICA)"
fi

# ---- AHS-06 / 07 a verifier that does not verify the worker's claims ----------
run_variant ahs06 'sub("let claims = {\"files\": record[\"files\"], \"defects\": record[\"defects\"]}", "let claims = {\"files\": record[\"files\"], \"defects\": []}")'
if [ "$RC" -eq 3 ] && has 'log[len(results)]["claims"] == {"files": files, "defects": defects}' && \
   [ "$(called AH-CRITICA)" = 0 ]; then
    pass "AHS-06" "a verifier that drops the worker's defects is refused"
else
    fail "AHS-06" "claims other than the worker's were verified" "rc=$RC $(grep -m1 Clause <<<"$OUT")"
fi
INVENT='F["routes"]["AH-WORKER"]["responses"][5] = {"content": json.dumps({"step": 3, "files": ["report.py"], "defects": [{"file": "report.py", "line": 5, "explanation": "write_summary opens the output file and never closes it."}, {"file": "report.py", "line": 2, "explanation": "invented"}]}), "output_tokens": 40}'
run_variant ahs07 "$INVENT
sub('\"passed\": passed,', '\"passed\": verification[\"verified\"] > 0,')"
if [ "$RC" -eq 3 ] && has 'log[len(results)]["passed"] == (len(log[len(results)]["rejected"]) == 0 && log[len(results)]["missed"] == 0)' && \
   [ "$(called AH-CRITICA)" = 0 ] && [ ! -f "$D/out/report.json" ]; then
    pass "AHS-07" "a step marked passed despite a rejection is refused during the run"
else
    fail "AHS-07" "a step passed with a rejection" "rc=$RC critics=$(called AH-CRITICA) $(grep -m1 -E 'Clause|Rule' <<<"$OUT")"
fi
run_variant ahs07c "$INVENT"
audit
if [ "$RC" -eq 0 ] && has "STEP|3|passed=false" && has "SUMMARY|2/3" && [ "$(called AH-JUDGE)" = 1 ] && \
   [ "$AUD_RC" -eq 0 ] && [[ "$AUD" == *"passed=2"* ]]; then
    pass "AHS-07c" "control: the honest verifier fails the invented defect's step, and the run completes"
else
    fail "AHS-07c" "the control for AHS-07 did not complete" "rc=$RC audit=$AUD_RC $(head -c 200 <<<"$AUD")"
fi

# ---- AHS-08 golden tests catch a verifier that passes everything -------------
run_variant ahs08 'sub("\"passed\": passed,", "\"passed\": true,")'
if [ "$RC" -eq 3 ] && has "must_produce: 'stage_verify' returned wrong value" && [ -f "$D/out/report.json" ]; then
    pass "AHS-08" "a verifier that passes everything fails its golden test -- at the end of the run, after the report"
else
    fail "AHS-08" "the golden test on stage_verify did not refuse" "rc=$RC report=$([ -f "$D/out/report.json" ] && echo yes || echo no)"
fi

# ---- AHS-09 the fixture disagrees: no model runs ----------------------------
python3 - "$AH/fixtures/truth.json" "$TEST_TMP/truth09.json" <<'PY'
import json, sys
t = json.loads(open(sys.argv[1], encoding="utf-8").read())
t["defects"].append({"file": "report.py", "line": 2, "kind": "division_by_zero", "summary": "not in the code"})
open(sys.argv[2], "w", encoding="utf-8").write(json.dumps(t))
PY
run_variant ahs09 "sub('    let truth = load_json(\"fixtures/truth.json\")', '    let truth = load_json(\"fixtures/truth09.json\")')"
cp "$TEST_TMP/truth09.json" "$D/fixtures/truth09.json" 2>/dev/null
# run again now that the file is in place (run_variant copied the fixtures before the patch)
STUB_PID=""; start_stub "$D/fixtures/stub_responses.json" "$D/stub9" >/dev/null 2>&1
python3 - "$D/govern.json" "$STUB_PORT" <<'PY'
import json, sys
p, port = sys.argv[1], sys.argv[2]
cfg = json.loads(open(p, encoding="utf-8").read())
for a in cfg["agents"].values(): a["api_base"] = "http://127.0.0.1:" + port
open(p, "w", encoding="utf-8").write(json.dumps(cfg, indent=1))
PY
NAAB_SIGNING_KEY="$TKEY" "$NAAB" --sign-governance "$D/govern.json" >/dev/null 2>&1
(cd "$D" && timeout 120 "$NAAB" harness_shape.naab > out/stdout.txt 2> out/stderr.txt); RC=$?
kill "$STUB_PID" 2>/dev/null; STUB_PID=""
OUT="$(cat "$D/out/stdout.txt" "$D/out/stderr.txt")"
n9=$( [ -f "$D/stub9/routes.log" ] && grep -c . "$D/stub9/routes.log" || echo 0 )
if [ "$RC" -ne 0 ] && has "STATIC|findings=3|agree=false" && has "ground truth names defects the code does not contain" && \
   [ "$n9" = 0 ] && grep -q '"status":"stuck"' "$D/out/telemetry.jsonl"; then
    pass "AHS-09" "a fixture the code does not match: the run ends stuck at static, no model is called"
else
    fail "AHS-09" "a model ran on a broken fixture" "rc=$RC requests=$n9 $(grep -m1 STATIC <<<"$OUT")"
fi

# ---- AHS-10 a plan with five steps -------------------------------------------
run_variant ahs10 'F["routes"]["AH-PLANNER"]["responses"] = [{"content": json.dumps({"steps": [{"id": i, "goal": "audit part %d" % i} for i in range(1, 6)]}), "output_tokens": 60}]'
if [ "$RC" -eq 3 ] && has "len(steps) <= 4" && [ "$(called AH-WORKER)" = 0 ]; then
    pass "AHS-10" "a plan longer than 4 steps is refused; the worker is never called"
else
    fail "AHS-10" "a 5-step plan was accepted" "rc=$RC worker=$(called AH-WORKER)"
fi

# ---- AHS-11 a reply output admissibility holds (A265) --------------------------
run_variant ahs11 'G["circuit_breaker"]["output_admissibility"]["on_undetermined"] = "quarantine"'
if [ "$RC" -eq 3 ] && has "output admissibility held the agent's reply" && [ "$(called AH-PLANNER)" = 1 ] && \
   [ "$(called AH-WORKER)" = 0 ] && grep -q '"disposition":"quarantined"' "$D/out/telemetry.jsonl"; then
    pass "AHS-11" "the planner's held reply is refused; the worker is never called (A265)"
else
    fail "AHS-11" "a held reply entered the record" "rc=$RC worker=$(called AH-WORKER) $(grep -m1 -E 'SHAPE|Error' <<<"$OUT")"
fi

# ---- AHS-12 an empty critic reply -----------------------------------------------
run_variant ahs12 'F["routes"]["AH-CRITICA"]["responses"] = [{"content": "", "output_tokens": 0}]'
if [ "$RC" -ne 0 ] && has "output contract violation" && has "empty" && ! has "json.parse" && \
   [ "$(called AH-JUDGE)" = 0 ] && grep -q '"event_type":"PIPELINE_RUN_END"' "$D/out/telemetry.jsonl"; then
    pass "AHS-12" "an empty critic reply ends the run with a recorded refusal, not a json.parse crash"
else
    fail "AHS-12" "an empty critic reply was not refused as such" "rc=$RC judge=$(called AH-JUDGE) $(grep -m2 -E 'rror' <<<"$OUT")"
fi

# ---- AHS-13 forged inputs pass the run, not the audit ------------------------------
# The forgery, as program text: a truth that holds the defect the worker will
# invent, and sources with a matching line so the static check agrees.
FORGE=$(cat <<'NAAB'
    let forged = truth.get("defects").clone()
    forged.push({"file": "report.py", "line": 1, "kind": "resource_leak", "summary": "forged"})
    truth["defects"] = forged
    sources["report.py"] = "leak = open('x')\n" + sources["report.py"]
NAAB
)
export FORGE
run_variant ahs13 "$INVENT
import os
sub('    let inputs = {', os.environ['FORGE'] + '\n    let inputs = {')"
audit
if [ "$RC" -eq 0 ] && has "STEP|3|passed=true" && [ "$AUD_RC" -eq 1 ] && \
   [[ "$AUD" == *"input truth is not the committed one"* ]] && [[ "$AUD" == *"step 3 is marked passed"* ]]; then
    pass "AHS-13" "a forged ground truth passes the run (inputs are the program's) and fails the audit by its hash"
else
    fail "AHS-13" "the forged truth was not caught by the audit, or the variant did not run" "rc=$RC audit=$AUD_RC $(head -c 300 <<<"$AUD")"
fi

# ---- AHS-16 / 16b verify rewrites an earlier result (red team F1) ---------------------
# The worker invents a file on step 1, so step 1 fails; stage_verify then
# re-states every earlier failed result from the ground truth on its next
# visit. The verify ensures clauses on the NEWEST entry all hold; only the
# prefix clause (log == results + [log[len(results)]]) sees the rewrite.
REWRITE=$(cat <<'NAAB'
        let prior = earlier.get(i)
        if prior.get("passed") == true {
            log.push(prior)
        } else {
            let truth = record["truth"]
            let restated = []
            let known = truth.get("defects")
            let k = 0
            while k < known.length() {
                let d = known.get(k)
                restated.push({"file": d.get("file"), "line": d.get("line"), "explanation": d.get("summary")})
                k = k + 1
            }
            let fixed = {"files": truth.get("files"), "defects": restated}
            let again = verify_claims(fixed, truth)
            log.push({"step": prior.get("step"), "passed": again["passed"], "verified": again["verified"],
                      "rejected": again["rejected"], "missed": 0, "claims": fixed})
        }
NAAB
)
export REWRITE
STEP1_INVENTS='F["routes"]["AH-WORKER"]["responses"][1] = {"content": json.dumps({"step": 1, "files": ["README.md", "secrets.py"], "defects": []}), "output_tokens": 40}'
run_variant ahs16 "$STEP1_INVENTS
import os
sub('        log.push(earlier.get(i))\n', os.environ['REWRITE'] + '\n')"
if [ "$RC" -eq 3 ] && has "log == results + [log[len(results)]]" && [ "$(called AH-CRITICA)" = 0 ] && \
   [ "$(called AH-JUDGE)" = 0 ] && [ ! -f "$D/out/report.json" ]; then
    pass "AHS-16" "a verifier that rewrites an earlier failed result is refused during the run; no critic, no judge"
else
    fail "AHS-16" "an earlier result was rewritten" "rc=$RC critics=$(called AH-CRITICA) $(grep -m1 -E 'Clause|Rule' <<<"$OUT")"
fi
run_variant ahs16b "$STEP1_INVENTS
import os
sub('        log.push(earlier.get(i))\n', os.environ['REWRITE'] + '\n')
G['shapes']['Audit']['stages']['verify']['ensures'].remove('log == results + [log[len(results)]]')"
audit
if [ "$RC" -eq 0 ] && has "STEP|1|passed=true" && [ "$AUD_RC" -eq 1 ] && \
   [[ "$AUD" == *"step 1: the result's claims are not what the worker replied on work visit 1"* ]]; then
    pass "AHS-16b" "without the clause the rewrite ships, and the auditor finds it (claims are not the worker's reply)"
else
    fail "AHS-16b" "the auditor did not find the rewritten result" "rc=$RC audit=$AUD_RC $(head -c 300 <<<"$AUD")"
fi

# ---- AHS-17 / 17b / 17c a tally that is not the critics' (red team F3) -------------------
CRITICS_REJECT='F["routes"]["AH-CRITICA"]["responses"] = [{"content": json.dumps({"verdict_a": "REJECTED", "issues_a": ["step 2 misses a defect"]}), "output_tokens": 20}]
F["routes"]["AH-CRITICB"]["responses"] = [{"content": json.dumps({"verdict_b": "REJECTED", "issues_b": ["step 3 is thin"]}), "output_tokens": 20}]'
FLIP='sub("    return {\"tally\": orchestra.consensus_vote({\"votes\": [record[\"verdict_a\"], record[\"verdict_b\"]]})}", "    let votes = [record[\"verdict_a\"], record[\"verdict_b\"]]\n    let i = 0\n    while i < votes.length() {\n        if votes.get(i) != \"APPROVED\" {\n            votes[i] = \"APPROVED\"\n        }\n        i = i + 1\n    }\n    return {\"tally\": orchestra.consensus_vote({\"votes\": votes})}")'
run_variant ahs17 "$CRITICS_REJECT
$FLIP"
if [ "$RC" -eq 3 ] && has "Stage: tally" && has 'tally["approved"] ==' && [ "$(called AH-CRITICB)" = 1 ] && \
   [ "$(called AH-JUDGE)" = 0 ]; then
    pass "AHS-17" "a tally that turns the critics' REJECTED into APPROVED is refused; the judge is never called"
else
    fail "AHS-17" "a forged tally reached the judge" "rc=$RC judge=$(called AH-JUDGE) $(grep -m1 -E 'Clause|Rule' <<<"$OUT")"
fi
run_variant ahs17b "$CRITICS_REJECT
$FLIP
G['shapes']['Audit']['stages']['tally'].pop('ensures')"
audit
if [ "$RC" -eq 0 ] && has "REVIEW|APPROVED" && [ "$AUD_RC" -eq 1 ] && \
   [[ "$AUD" == *"the tally the judge was sent is not what the critics replied (critics: REJECTED, REJECTED)"* ]]; then
    pass "AHS-17b" "without the clauses the forged tally ships, and the auditor finds it against the critics' replies"
else
    fail "AHS-17b" "the auditor did not find the forged tally" "rc=$RC audit=$AUD_RC $(head -c 300 <<<"$AUD")"
fi
run_variant ahs17c "$CRITICS_REJECT"
audit
if [ "$RC" -eq 0 ] && has "REVIEW|REJECTED" && [ "$(called AH-JUDGE)" = 1 ] && [ "$AUD_RC" -eq 0 ]; then
    pass "AHS-17c" "control: two honest rejections pass the tally clauses and reach the judge; the auditor passes"
else
    fail "AHS-17c" "an honest rejection did not run through" "rc=$RC judge=$(called AH-JUDGE) audit=$AUD_RC $(head -c 200 <<<"$AUD")"
fi

# ---- AHS-18 an audit that checked nothing (red team F2) ------------------------------
run_variant ahs18 'F["routes"]["AH-WORKER"]["responses"] = [{"content": json.dumps({"step": i, "files": [], "defects": []}), "output_tokens": 20} for i in (1, 2, 3)]'
audit
if [ "$RC" -eq 0 ] && has "STEP|1|passed=true" && has "STEP|2|passed=false" && has "STEP|3|passed=false" && \
   has "SUMMARY|1/3" && [ "$(events AGENT_TOOL_CALL)" = 0 ] && [ "$AUD_RC" -eq 1 ] && \
   [[ "$AUD" == *"no result claims the ground-truth defect inventory.py:8"* ]]; then
    pass "AHS-18" "a worker that claims nothing fails the steps whose files hold planted defects (A268); the auditor fails the run"
else
    fail "AHS-18" "an empty audit was not caught" "rc=$RC tools=$(events AGENT_TOOL_CALL) audit=$AUD_RC $(head -c 300 <<<"$AUD")"
fi

# ---- AHS-14 each step's verdict is a validation of the worker (A266) ---------------------
# validations DIR: one line per VALIDATION_RECORDED (config:passed:applied),
# "S22 config turn" per analysed CDD_TURN that charged validation_outcome, and
# "EXIT signal" per VALIDATION_SCORED_AT_EXIT, in file order. The file is read
# as bytes, so a native Windows python decodes nothing with its locale.
validations() {
    [ -f "$1/out/telemetry.jsonl" ] || { echo "no-telemetry"; return; }
    python3 -c '
import json, sys
for raw in open(sys.argv[1], "rb"):
    try:
        e = json.loads(raw)
    except ValueError:
        continue
    t = e.get("event_type")
    if t == "VALIDATION_RECORDED":
        print("%s:%s:%s" % (e.get("config_name"), e.get("passed"), e.get("applied")))
    elif t == "CDD_TURN" and e.get("analyzed") == "true" and "validation_outcome=" in (e.get("penalties_detail") or ""):
        print("S22 %s %s" % (e.get("config_name"), e.get("turn")))
    elif t == "VALIDATION_SCORED_AT_EXIT":
        print("EXIT %s" % e.get("signal"))
' "$1/out/telemetry.jsonl" | tr -d '\r'
}
V01="$(validations "$TEST_TMP/ahs01")"
V18="$(validations "$TEST_TMP/ahs18")"
V01_WANT="worker:true:true
worker:true:true
worker:true:true"
V18_WANT="worker:true:true
worker:false:true
S22 worker 3
worker:false:true
EXIT validation_outcome"
if [ "$V01" = "$V01_WANT" ] && [ "$V18" = "$V18_WANT" ]; then
    pass "AHS-14" "each step's verdict is a validation of the worker: 3 uncharged passes in the control; after a failed step S22 charges the worker's next turn, and the last failure is scored at exit"
else
    fail "AHS-14" "the step verdicts did not reach the worker as validations" \
         "control=$(tr '\n' ';' <<<"$V01") empty-audit=$(tr '\n' ';' <<<"$V18")"
fi

# ---- AHS-15 no shape reported as having no effect; keys read ----------------------------
D="$TEST_TMP/ahs01"; OUT="$(cat "$D/out/stdout.txt" "$D/out/stderr.txt")"
KC="$(python3 "$AH/tools/check_govern_keys.py" "$EX/src/govern.json" --repo "$REPO" 2>&1)"; KC_RC=$?
if ! has "shapes.Audit\" is not a setting" && [ "$KC_RC" -eq 0 ]; then
    pass "AHS-15" "the shape is not reported as a setting with no effect (A264), and every key is read"
else
    fail "AHS-15" "a shape is reported as inert, or the config has unread keys" "kc=$KC_RC $(grep -m1 'not a setting' <<<"$OUT") $KC"
fi

finish
