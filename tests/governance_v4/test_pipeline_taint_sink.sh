#!/usr/bin/env bash
# ============================================================
# test_pipeline_taint_sink.sh -- agent.pipeline's stage-to-stage sends answer
# to a configured agent.send taint sink, as a direct send does (A242, Bundle
# 23 PR 1)
#
# THE DEFECT (observed on master 62ed81e8, stub, enforce)
#
# With taint_tracking.sinks ["agent.send"] at hard, sending an agent's reply
# to another agent with agent.send() is refused (exit 3, the second agent is
# never called), while agent.pipeline([c, p], msg) sends the same kind of
# value -- c's reply -- to p, exit 0. The VM checks a stdlib call's arguments
# at the call; agentPipeline() calls agentSend() for every stage internally,
# where no sink check runs.
#
# THE FIX
#
# Before each stage after the first, agentPipeline() asks the configured sinks
# about the message it is about to send -- the previous stage's reply, model
# output and so tainted -- through checkTaintedValueAtSink() with the sink
# name agent.send, as the VM does for a tainted argument (one helper,
# checkAgentMessageSink(), which Bundle 23's agent.run_shape will share).
#
#   PT-00  CONTROL: with no sink configured, the pipeline runs to its last stage
#   PT-01  CONTROL: the direct send of a reply is refused at hard (the sink is live)
#   PT-02  the pipeline's stage-2 send is refused at hard; the second agent is
#          never called (master: it was called, exit 0)
#   PT-03  CONTROL: a sink list without agent.send leaves the pipeline running
#   PT-04  at advisory the pipeline runs and the stage-2 send is recorded as a
#          taint violation, as the direct send is (PT-04c) -- the check runs,
#          it does not only refuse (master: nothing recorded)
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   P1 agentPipeline() does not call checkAgentMessageSink() -> PT-02, PT-04
#   P2 the helper checks a sink name nothing lists           -> PT-02, PT-04
#   P3 the first stage's message checked too (it is the      -> PT-02c
#      program's own string, not model output)
# On master 62ed81e8: PT-02 and PT-04 red; the controls green (observed).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
STUB_PORT=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_pipetaint_XXXXXX")
cleanup() { stop_stub 2>/dev/null; rm -rf "$TEST_TMP"; }
trap cleanup EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
echo "=== test_pipeline_taint_sink.sh ==="
if [ ! -x "$NAAB" ]; then echo "  UNMEASURABLE: naab-lang not built"; exit 1; fi
export FAKE_KEY_PTS="fake-key-pipetaint"

FIXTURE='{"routes": {"ROLE-CODER": {"responses": [{"content": "print(1)"}]}, "ROLE-PUBLISHER": {"responses": [{"content": "published"}]}}}'
# case_run ID TAINT_JSON BODY -> RC OUT, files in $D
case_run() {
    D="$TEST_TMP/$1"; mkdir -p "$D"
    printf '%s\n' "$FIXTURE" > "$D/fixture.json"
    if ! start_stub "$D/fixture.json" "$D"; then OUT="STUB-FAILED"; RC=99; return; fi
    local taint_line=""
    [ -n "$2" ] && taint_line="\"taint_tracking\": $2,"
    cat > "$D/govern.json" <<EOF
{"mode": "enforce", "security": {"sandbox_level": "elevated"},
 "telemetry": {"enabled": true, "output_file": "tele.jsonl"},
 $taint_line
 "agents": {
  "coder": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:$STUB_PORT",
    "api_key_env": "FAKE_KEY_PTS", "max_tokens": 100, "retry": {"max_attempts": 1},
    "system_prompt": "ROLE-CODER writes code"},
  "publisher": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:$STUB_PORT",
    "api_key_env": "FAKE_KEY_PTS", "max_tokens": 100, "retry": {"max_attempts": 1},
    "system_prompt": "ROLE-PUBLISHER publishes code"}}}
EOF
    python3 -c 'import json,sys; json.load(sys.stdin.buffer)' < "$D/govern.json" || { OUT="BAD-FIXTURE"; RC=98; stop_stub; return; }
    printf 'use agent\nmain {\n    let c = agent.create("coder")\n    let p = agent.create("publisher")\n%s\n}\n' "$3" > "$D/t.naab"
    RC=0; OUT=$(cd "$D" && timeout 60s "$NAAB" run t.naab 2>&1) || RC=$?
    stop_stub
}
publisher_called() { grep -lF "ROLE-PUBLISHER" "$D"/req_*.json 2>/dev/null | wc -l | tr -d ' '; }
taint_rows() {
    [ -f "$D/tele.jsonl" ] || { echo 0; return; }
    python3 -c '
import json, sys
n = 0
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    try: e = json.loads(line)
    except Exception: continue
    if e.get("event_type") == "RuleViolation" and "taint" in str(e.get("rule_name", "")):
        n += 1
print(n)' "$D/tele.jsonl"
}
PIPE='    print("SENT=" + agent.pipeline([c, p], "write it").get("content"))'
DIRECT='    let r = agent.send(c, "write it")
    print("SENT=" + agent.send(p, r.get("content")).get("content"))'
HARD='{"enabled": true, "sinks": ["agent.send"], "level": "hard"}'
ADV='{"enabled": true, "sinks": ["agent.send"], "level": "advisory"}'

case_run pt00 "" "$PIPE"
if [ "$OUT" = "STUB-FAILED" ] || [ "$OUT" = "BAD-FIXTURE" ]; then
    unm PT-00 "harness did not start ($OUT)"; echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
fi
if [ "$RC" = 0 ] && grep -q '^SENT=published' <<<"$OUT" && [ "$(publisher_called)" = 1 ]; then
    pass PT-00 "CONTROL: with no sink configured, the pipeline reaches its last stage"
else fail PT-00 "the harness does not run a pipeline; nothing below can be read" "rc=$RC $(head -c 300 <<<"$OUT")"
     echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1; fi

case_run pt01 "$HARD" "$DIRECT"
if [ "$RC" = 3 ] && [ "$(publisher_called)" = 0 ]; then pass PT-01 "CONTROL: the direct send of a reply is refused at hard"
else fail PT-01 "the sink is not live for a direct send; PT-02 is UNMEASURABLE" "rc=$RC pub=$(publisher_called)"; fi

case_run pt02 "$HARD" "$PIPE"
if [ "$RC" = 3 ] && [ "$(publisher_called)" = 0 ] && ! grep -q '^SENT=' <<<"$OUT"; then
    pass PT-02 "the pipeline's stage-2 send is refused at hard; the second agent is never called"
else fail PT-02 "the pipeline sent model output past the sink" "rc=$RC pub=$(publisher_called)"; fi
# The first stage's message is the program's own string, not model output.
case_run pt02c "$HARD" '    print("SENT=" + agent.pipeline([c], "write it").get("content"))'
if [ "$RC" = 0 ] && grep -q '^SENT=print(1)' <<<"$OUT"; then pass PT-02c "CONTROL: a one-stage pipeline (the program's own message) runs under the sink"
else fail PT-02c "the program's own message was refused" "rc=$RC $(head -c 200 <<<"$OUT")"; fi

case_run pt03 '{"enabled": true, "sinks": ["file.write"], "level": "hard"}' "$PIPE"
if [ "$RC" = 0 ] && grep -q '^SENT=published' <<<"$OUT"; then pass PT-03 "CONTROL: a sink list without agent.send leaves the pipeline running"
else fail PT-03 "an unrelated sink refused the pipeline" "rc=$RC $(head -c 200 <<<"$OUT")"; fi

case_run pt04 "$ADV" "$PIPE"; p_rows=$(taint_rows); p_rc=$RC; p_out=$OUT
case_run pt04c "$ADV" "$DIRECT"; d_rows=$(taint_rows)
if [ "$d_rows" -ge 1 ] && [ "$RC" = 0 ]; then pass PT-04c "CONTROL: at advisory the direct send runs and is recorded ($d_rows)"
else fail PT-04c "the advisory direct send was not recorded; PT-04 is UNMEASURABLE" "rc=$RC rows=$d_rows"; fi
if [ "$p_rc" = 0 ] && grep -q '^SENT=published' <<<"$p_out" && [ "$p_rows" -ge 1 ]; then
    pass PT-04 "at advisory the pipeline runs and its stage-2 send is recorded ($p_rows)"
else fail PT-04 "the pipeline's stage-2 send was not checked at advisory" "rc=$p_rc rows=$p_rows"; fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && [ "$UNM" -eq 0 ]
