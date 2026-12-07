#!/usr/bin/env bash
# ============================================================
# test_shapes.sh -- pipeline shapes: agent.run_shape() runs the stages a
# govern.json shape declares, and the engine holds the record (Bundle 23 PR 2)
#
# Every arm drives the real naab-lang against tests/helpers/agent_stub.py and
# is read through the stub's request log (which agent was called, what it was
# sent), the returned record and trail, and telemetry -- never an exit code
# alone. A refusal arm is paired with a success through the same fixture.
#
# What R1-R6 (the Phase 0 reproductions on master 62ed81e8) become here:
#   R1 a script forges "passed"       -> SH-05 (inputs refused), SH-19 (no
#                                        direct use of the shape's agents)
#   R2 a stale approval ships         -> SH-03
#   R3 a step skipped                 -> SH-02, SH-00's requires
#   R4 unbounded retries              -> SH-02 (exhausted at the cap)
#   R5 asked != checked               -> SH-08 (the schema sent is the one checked)
#   R6 no hand-off record             -> SH-12
#
# Arms (UNMEASURABLE when the stub does not start):
#   SH-00  CONTROL: generate -> validate -> publish completes; each agent is
#          called once; the record holds every field
#   SH-01  a failed validation routes back to generate; visit 2 is sent the
#          errors validate wrote; the run completes
#   SH-02  generate keeps failing: exhausted at its cap of 3; publish never
#          called (SH-00 is the control that the stub logs the publisher)
#   SH-03  a rewritten code clears the pass that read the old code, so
#          validate runs again before publish; with invalidate_downstream
#          false the pass is kept and the record names it stale
#   SH-04  ownership: an agent reply holding another stage's field is refused;
#          with allow_extra_fields true the key is dropped and never stored
#   SH-05  inputs: a stage-owned field ("passed") in inputs is refused before
#          any agent is called; an undeclared input too
#   SH-06  an empty reply, a non-JSON reply, an empty string where non_empty,
#          and a number where a string is declared are each refused
#   SH-07  ensures: a clause that does not hold refuses the write
#   SH-08  no clause text in any request; the reads and the schema are there
#          (positive control); the probe flags a planted request; with
#          inject_prompt false the message is the reads alone
#   SH-09  fn: binds to the entry program's declaration -- a module's
#          same-named function does not run; a lambda in a variable and a
#          two-parameter function are refused
#   SH-10  load refusals, each beside a twin that loads (exit 4 vs a run)
#   SH-11  the reload ratchet refuses any change to a shape; an unchanged
#          config is accepted (naab-gov ratchet, the reload's own decision)
#   SH-12  telemetry: chain verifies; field hashes recompute; a distinctive
#          token sent to the agent is in the stub log and not in telemetry
#   SH-13  levels: detect is catchable, advisory returns status "refused"
#          with the bad field unwritten, hard exits 3
#   SH-14  no VM (--tree-walk under audit): refused; the VM twin completes
#   SH-15  function-scope AGENT_SEND binds run_shape
#   SH-16  a run started from an fn: actor, or from a stage agent's tool, is
#          refused
#   SH-17  pipeline_separation: a stage whose actor wrote a field it reads is
#          refused before any agent is called; distinct actors run
#   SH-18  immutable: a second write of an immutable field is refused; the
#          mutable twin rewrites it
#   SH-19  exclusive actors: agent.create() of a shape's agent is refused, an
#          agent no shape names is created, exclusive_actors false creates
#          it (with the load notice)
#   SH-19b an fn: actor's own agent.create() of a shape's agent is refused
#          during a run (the exemption is an argument, not a "run in
#          progress" flag)
#   SH-20  handles across runs: run 2's first request carries no run-1
#          conversation, CDD's turn count continues, the agent count does not
#          grow; on identical replies run 2 fires no signal run 1 did not
#          (20b); S13 scores run 2 against run 2's instructions only (20c)
#   SH-21  a run inside an async fn is refused; the same call in main runs
#   SH-22  taint: a stage message carrying an agent's reply meets an
#          agent.send sink (22); the record an agent wrote is tainted (22r); a
#          tainted input reaches generate's message (22i)
#   SH-23  a stage's verdict is a validation of the agent stage it judges
#          (decision 33, A266): each validate visit records on generate's
#          handle (a fail, then a pass); SH-23s CDD's S22 fires on generate's
#          next turn after the failure; SH-23d detail and evidence reach it;
#          SH-23n a judged stage that has not run in this run gets nothing,
#          and the visit says so; SH-23r replay reads the trail; SH-23c
#          CONTROL: without validates nothing is recorded
#   SH-24  the loader refuses a judged stage that is not an agent stage, a
#          stage judging itself, a field that is not a bool this stage writes,
#          a detail or evidence of the wrong type, an unknown or missing key;
#          SH-24.0 the twins that load
#   SH-04i allow_extra_fields: an undeclared key inside a dict input is dropped
#   SH-12k an undeclared key in a reply is refused without its name being
#          shown or recorded (F7: a refusal's message is in telemetry)
#   SH-12b a HARD refusal and a throwing fn: actor each close the trail
#          (PIPELINE_RUN_END refused / error) and are counted at the end
#   SH-19r agent.run() of a shape's agent is refused
#   SH-R   shapes.rationale is the refusal's Why line (none when none written)
#   SH-M   naab-gov manifest infer lists a literal shape's agents
#   SH-T   the example's shape is the template's, and the example runs it
#   SH-D   defaults: required_at_entry absent | false | true, max_visits
#          absent | set; (level, exclusive_actors, allow_extra_fields,
#          inject_prompt, invalidate_downstream, immutable: in the arms above)
#
# Kill table (each mutant applied alone, naab-lang rebuilt, this suite run;
# observed 2026-11-30 on the default build; the arms that turned red):
#   M1  inputs may set a stage-owned field              -> SH-05
#   M2  no exclusivity check in agent.create()          -> SH-19 SH-19x SH-19b
#   M3  exemption = "a run is in progress" (thread-     -> SH-19b
#       local), not the shape_owned argument
#   M4  conversation cleared, CDD conversation state    -> SH-20b SH-20c
#       kept (no beginNewConversation)
#   M5  history not cleared between runs                -> SH-20 (SH-20c unmeasurable)
#   M6  requires clause text appended to the message    -> SH-08
#   M7  ensures not evaluated                           -> SH-07
#   M8  no nested-run guard                             -> SH-16
#   M9  no tool guard                                   -> SH-16t
#   M10 no async-fn guard                               -> SH-21
#   M11 no separation check                             -> SH-17
#   M12 immutable not enforced                          -> SH-18
#   M13 extra keys always accepted (dropped only when   -> SH-04 SH-D.allow_extra_fields
#       allow_extra_fields)
#   M14 run_shape not on the AGENT_SEND list            -> SH-15
#   M15 refusals returned, never enforced               -> 21 arms (SH-04..SH-07, SH-09l/p,
#                                                          SH-13d/a/x, SH-14, SH-16/16t,
#                                                          SH-17, SH-18, SH-21, SH-D.*)
#   M16 telemetry carries the value, not its hash       -> SH-12
#   M17 the composed message not checked at the sink    -> SH-22 SH-22i
#   M18 agent-written fields not tainted                -> SH-22 SH-22r
#   M19 inputs do not take the call's taint             -> SH-22i
#   M20 a two-parameter function probed as an actor     -> SH-09p
#   M21 any executed chunk counts as the entry program  -> survives: equivalent (traced --
#                                                          no route makes a module's VM the
#                                                          thread's VM when run_shape runs)
#   M22 the run stops after its first visit             -> SH-00
#   M23 no load notice for invalidate_downstream false  -> SH-03f
#   M24 an undeclared key inside a dict input kept      -> survived the first batch (no arm
#                                                          passed a dict input); SH-04i added
#   Second batch, after the arms below the first table were added:
#   M15b refusals returned, never enforced (after the    -> 23 arms (as M15, plus SH-R, SH-12b)
#        status is set before enforce())
#   M24  (again)                                         -> SH-04i
#   M25  a shape refusal finds no rationale              -> SH-R
#   M26b manifest infer lists no shape agent             -> SH-M
#   M27  S21's fingerprints kept across runs             -> SH-20b
#   M28  S13's instructions kept across runs             -> SH-20c
#   M29  a run an exception ends leaves its trail open   -> SH-12b
#   M30  the status set after enforce() (a HARD refusal  -> SH-12b
#        closes its trail as "error")
#   M31  PIPELINE_VISIT left out of eventClassTable()    -> GE-00 (test_guidance_efficacy.sh)
#   M32  the undeclared key's name shown again           -> SH-12k
# A266's mutants (Bundle 24 PR 6; observed 2026-12-07, 83 arms):
#   V1  the verdict never recorded (applied = true)      -> SH-23 SH-23s SH-23d
#   V2  a judged stage that has not run is recorded too  -> SH-23n
#   V3  a stage may judge itself                         -> SH-24.2
#   V4  a stage may judge an fn: stage                   -> SH-24.1
#   V5  a validates field the stage does not write       -> SH-24.4
#   V6  a validates field of any type                    -> SH-24.3 SH-24.6
#   V7  the detail field never read                      -> SH-23d
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
NAAB_GOV="$(dirname "$NAAB")/naab-gov"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
STUB_PORT=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_shapes_XXXXXX")
cleanup() { stop_stub 2>/dev/null; if [ -n "${SHAPES_KEEP:-}" ]; then echo "kept: $TEST_TMP"; else rm -rf "$TEST_TMP"; fi; }
trap cleanup EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
finish() { echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; [ "$FAIL" = 0 ] && [ "$UNM" = 0 ]; exit $?; }
echo "=== test_shapes.sh ==="
if [ ! -x "$NAAB" ]; then echo "  UNMEASURABLE: naab-lang not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1; fi
export FAKE_KEY_SH="fake-key-shapes"

# ---------------------------------------------------------------------------
# The fixture. A config is assembled by python from pieces in the environment
# (no path crosses into the helper; MSYS rewrites none of it):
#   SHAPES  the "shapes" section (JSON text)
#   EXTRA   more top-level keys (a JSON object's text, merged)
#   AGENTX  per-agent additions (a JSON object: name -> keys merged)
# Agents: gen, val, pub, other -- each with a ROLE-<NAME> token in its
# system prompt, by which the stub routes and the arms count requests.
# ---------------------------------------------------------------------------
mkconf() {
    STUB_PORT="$STUB_PORT" python3 - "$1" <<'PY'
import json, os, sys
port = os.environ["STUB_PORT"]
def agent(token):
    return {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:" + port,
            "api_key_env": "FAKE_KEY_SH", "max_tokens": 100, "max_turns": 50,
            "retry": {"max_attempts": 1}, "system_prompt": token + " does its stage"}
cfg = {"mode": os.environ.get("MODE", "enforce"), "security": {"sandbox_level": "elevated"},
       "telemetry": {"enabled": True, "output_file": "tele.jsonl"},
       "agents": {n: agent("ROLE-" + n.upper()) for n in ("gen", "val", "pub", "other")}}
for n, extra in json.loads(os.environ.get("AGENTX") or "{}").items():
    cfg["agents"][n].update(extra)
if os.environ.get("SHAPES"):
    cfg["shapes"] = json.loads(os.environ["SHAPES"])
cfg.update(json.loads(os.environ.get("EXTRA") or "{}"))
with open(sys.argv[1], "w", encoding="utf-8") as f:
    json.dump(cfg, f, indent=1)
PY
}

# The shape of the plan's sketch. generate writes code (and reads the errors
# validate wrote, when there are any); validate is a declared function;
# publish runs only on a pass.
BASE_SHAPES='{"level": "hard", "pipe": {
  "entry": "generate", "terminal": ["publish"],
  "fields": {"task": {"type": "string", "required_at_entry": true},
             "code": {"type": "string", "non_empty": true},
             "errors": {"type": "array", "items": "string"},
             "passed": {"type": "bool"},
             "published": {"type": "bool"}},
  "stages": {
    "generate": {"actor": "agent:gen", "reads": ["task"], "optional_reads": ["errors"],
                 "writes": ["code"], "next": ["validate"], "max_visits": 3},
    "validate": {"actor": "fn:run_tests", "reads": ["code"], "writes": ["passed", "errors"],
                 "next": ["publish", "generate"]},
    "publish":  {"actor": "agent:pub", "reads": ["code", "passed"], "writes": ["published"],
                 "requires": ["passed == true"]}}}}'

# The validator every arm's program declares: code passes when it says GOOD.
RUN_TESTS='fn run_tests(r) {
    if (r["code"].contains("GOOD")) {
        return {"passed": true, "errors": []}
    }
    return {"passed": false, "errors": ["the code does not say GOOD"]}
}'
DRIVER='main {
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    print("STATUS=" + res["status"])
    print("RECORD=" + json.stringify(res["record"]))
    let stages = []
    for v in res["visits"] { stages.push(v["stage"]) }
    print("TRAIL=" + stages.join(","))
    print("STALE=" + json.stringify(res["stale"]))
    print("REASONS=" + json.stringify(res["reasons"]))
}'

# arm ID FIXTURE_JSON [PROGRAM] [NAAB-ARGS...]: start the stub, write the
# config (SHAPES/EXTRA/AGENTX from the environment, SHAPES defaulting to
# BASE_SHAPES), run PROGRAM (default: RUN_TESTS + DRIVER). Sets D RC OUT.
arm() {
    D="$TEST_TMP/$1"; mkdir -p "$D"
    printf '%s\n' "$2" > "$D/fixture.json"
    if ! start_stub "$D/fixture.json" "$D"; then OUT="STUB-FAILED"; RC=99; return; fi
    SHAPES="${SHAPES-$BASE_SHAPES}" mkconf "$D/govern.json" || { OUT="BAD-FIXTURE"; RC=98; stop_stub; return; }
    printf 'use agent\nuse json\n%s\n' "${3:-$RUN_TESTS
$DRIVER}" > "$D/t.naab"
    if [ -n "${SETUP:-}" ]; then "$SETUP" "$D"; fi
    shift 3 2>/dev/null || shift $#
    RC=0; OUT=$(cd "$D" && timeout 60s "$NAAB" run "$@" t.naab 2>&1) || RC=$?
    stop_stub
}
# Requests routed to ROLE (gen/val/pub/other) in this arm.
# The stub writes routes.log at its first request, so no file is 0 requests --
# but only when the stub logged anything at all (stub.log), or this probe
# would read a dead stub as "never called".
called() {
    if [ ! -f "$D/routes.log" ]; then
        if [ -f "$D/stub.log" ]; then echo 0; else echo "no-stub-log"; fi
        return
    fi
    tr -d '\r' < "$D/routes.log" | grep -c " ROLE-$(tr '[:lower:]' '[:upper:]' <<<"$1")\$" || true
}
# The text of the Nth request routed to ROLE (1-based), every part joined.
req_text() {
    local n
    n=$(tr -d '\r' < "$D/routes.log" | awk -v r="ROLE-$(tr '[:lower:]' '[:upper:]' <<<"$1")" '$2 == r {print $1}' | sed -n "${2}p")
    [ -n "$n" ] || return 0
    python3 -c '
import json, sys
b = json.load(sys.stdin.buffer)
out = []
for c in b.get("contents", []):
    for p in c.get("parts", []):
        if "text" in p: out.append(c.get("role", "") + ": " + p["text"])
sys.stdout.buffer.write("\n".join(out).encode("ascii", "backslashreplace"))' < "$D/req_$n.json"
}
# Number of conversation entries in the Nth request routed to ROLE.
req_turns() {
    local n
    n=$(tr -d '\r' < "$D/routes.log" | awk -v r="ROLE-$(tr '[:lower:]' '[:upper:]' <<<"$1")" '$2 == r {print $1}' | sed -n "${2}p")
    [ -n "$n" ] || { echo none; return; }
    python3 -c 'import json, sys; print(len(json.load(sys.stdin.buffer).get("contents", [])))' < "$D/req_$n.json" | tr -d '\r'
}
line() { grep -m1 "^$1=" <<<"$OUT" | cut -d= -f2-; }
rules() {  # rule names of RuleViolation rows
    [ -f "$D/tele.jsonl" ] || return 0
    python3 -c '
import json, sys
for l in sys.stdin.buffer:
    try: e = json.loads(l)
    except Exception: continue
    if e.get("event_type") == "RuleViolation": print(e.get("rule_name", ""))' < "$D/tele.jsonl" | tr -d '\r'
}
reply() { printf '{"content": %s}' "$(python3 -c 'import json,sys; print(json.dumps(sys.argv[1]))' "$1" | tr -d '\r')"; }
GOOD_GEN=$(reply '{"code": "def parse(): return GOOD"}')
BAD_GEN=$(reply '{"code": "def parse(): return BAD"}')
PUB_OK=$(reply '{"published": true}')

# ---- SH-00 the control -------------------------------------------------------
arm sh00 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$OUT" = "STUB-FAILED" ] || [ "$OUT" = "BAD-FIXTURE" ]; then
    unm SH-00 "the harness did not start ($OUT)"; finish
fi
if [ "$RC" = 0 ] && [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,publish" ] && \
   [ "$(called gen)" = 1 ] && [ "$(called pub)" = 1 ] && \
   grep -q '"passed":true' <<<"$(line RECORD)" && grep -q '"published":true' <<<"$(line RECORD)" && \
   grep -q '"task":"write the parser"' <<<"$(line RECORD)"; then
    pass SH-00 "CONTROL: generate -> validate -> publish completes; the stub logs both agents"
else
    fail SH-00 "the harness does not run a shape; nothing below can be read" "rc=$RC $(head -c 400 <<<"$OUT")"
    finish
fi

# ---- SH-01 retry with the errors --------------------------------------------
arm sh01 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$BAD_GEN, $GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
v2=$(req_text gen 2)
if [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,generate,validate,publish" ] && \
   grep -q 'the code does not say GOOD' <<<"$v2" && ! grep -q 'the code does not say GOOD' <<<"$(req_text gen 1)" && \
   grep -q 'visit 2 of 3' <<<"$v2"; then
    pass SH-01 "a failed validation routes back to generate, whose visit 2 is sent the errors"
else
    fail SH-01 "the retry did not carry the errors" "trail=$(line TRAIL) status=$(line STATUS) v2=$(head -c 300 <<<"$v2")"
fi

# ---- SH-02 exhausted at the cap ----------------------------------------------
arm sh02 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$BAD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$RC" = 0 ] && [ "$(line STATUS)" = exhausted ] && [ "$(called gen)" = 3 ] && [ "$(called pub)" = 0 ] && \
   ! grep -q '"published"' <<<"$(line RECORD)" && grep -q 'generate' <<<"$(line REASONS)"; then
    pass SH-02 "generate keeps failing: exhausted after 3 visits, publish never called"
else
    fail SH-02 "the cap or the publish guard did not hold" "status=$(line STATUS) gen=$(called gen) pub=$(called pub)"
fi

# ---- SH-03 a stale pass is cleared -------------------------------------------
# generate -> [publish, validate]: on generate's second visit the code changes;
# the pass validate wrote for the OLD code must not let publish through.
STALE_SHAPES='{"level": "hard", "pipe": {
  "entry": "generate", "terminal": ["publish"],
  "fields": {"task": {"type": "string"}, "code": {"type": "string"}, "passed": {"type": "bool"},
             "published": {"type": "bool"}},
  "stages": {
    "generate": {"actor": "agent:gen", "reads": ["task"], "writes": ["code"], "next": ["publish", "validate"], "max_visits": 2},
    "validate": {"actor": "fn:run_tests", "reads": ["code"], "writes": ["passed"], "next": ["generate", "publish"]},
    "publish":  {"actor": "agent:pub", "reads": ["code", "passed"], "writes": ["published"], "requires": ["passed == true"]}}}}'
STALE_FN='fn run_tests(r) { return {"passed": true} }'
STALE_FIX="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN, $(reply '{"code": "def parse(): return REWRITTEN"}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
SHAPES="$STALE_SHAPES" arm sh03 "$STALE_FIX" "$STALE_FN
$DRIVER"
if [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,generate,validate,publish" ] && \
   grep -q 'REWRITTEN' <<<"$(line RECORD)" && [ "$(line STALE)" = "[]" ]; then
    pass SH-03 "the rewritten code clears the old pass: validate runs again before publish"
else
    fail SH-03 "a pass of the old code reached publish" "trail=$(line TRAIL) stale=$(line STALE)"
fi
SHAPES="${STALE_SHAPES/\"terminal\"/\"invalidate_downstream\": false, \"terminal\"}" arm sh03f "$STALE_FIX" "$STALE_FN
$DRIVER"
if [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,generate,publish" ] && \
   [ "$(line STALE)" = '["passed"]' ] && grep -q 'kept and marked stale' <<<"$OUT"; then
    pass SH-03f "invalidate_downstream false: the old pass is kept, the record names it stale, the load notice prints"
else
    fail SH-03f "the false twin does not keep-and-mark" "trail=$(line TRAIL) stale=$(line STALE)"
fi

# ---- SH-04 ownership ---------------------------------------------------------
FORGE_GEN=$(reply '{"code": "def parse(): return BAD", "passed": true}')
arm sh04 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$FORGE_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$RC" = 3 ] && [ "$(called pub)" = 0 ] && ! grep -q '^STATUS=' <<<"$OUT" && \
   grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
    pass SH-04 "an agent reply holding another stage's field (passed) is refused at hard"
else
    fail SH-04 "an agent wrote a field it does not own" "rc=$RC pub=$(called pub) rules=$(rules | tr '\n' ' ')"
fi
SHAPES="${BASE_SHAPES/\"terminal\"/\"allow_extra_fields\": true, \"terminal\"}" \
    arm sh04x "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$FORGE_GEN, $GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,generate,validate,publish" ]; then
    pass SH-04x "allow_extra_fields true: the forged key is dropped -- validate's own verdict routes the run"
else
    fail SH-04x "a dropped key reached the record" "trail=$(line TRAIL) status=$(line STATUS)"
fi

# ---- SH-05 forged inputs -----------------------------------------------------
FORGE_DRIVER='main {
    let res = agent.run_shape("pipe", {"task": "write the parser", "passed": true})
    print("STATUS=" + res["status"])
}'
arm sh05 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$BAD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$FORGE_DRIVER"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && [ "$(called pub)" = 0 ] && grep -qx 'shapes.pipe.inputs' <<<"$(rules)" && \
   grep -q "input 'passed' is not an entry field" <<<"$OUT"; then
    pass SH-05 "a stage-owned field in inputs is refused before any agent is called"
else
    fail SH-05 "the script set a field a stage owns" "rc=$RC gen=$(called gen) $(head -c 200 <<<"$OUT")"
fi
arm sh05u "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" "$RUN_TESTS
${FORGE_DRIVER/\"passed\": true/\"bogus\": 1}"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && grep -q "input 'bogus' is not an entry field" <<<"$OUT"; then
    pass SH-05u "an undeclared input is refused"
else
    fail SH-05u "an undeclared input was accepted" "rc=$RC gen=$(called gen)"
fi

# ---- SH-06 bad replies -------------------------------------------------------
i=0
for r in '""' '"this is not json"' '"{\"code\": \"\"}"' '"{\"code\": 5}"'; do
    i=$((i+1))
    arm "sh06_$i" "{\"routes\": {\"ROLE-GEN\": {\"responses\": [{\"content\": $r}]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
    if [ "$RC" = 3 ] && [ "$(called gen)" = 1 ] && [ "$(called pub)" = 0 ] && grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
        pass "SH-06.$i" "reply $r is refused; nothing downstream runs"
    else
        fail "SH-06.$i" "reply $r was not refused" "rc=$RC pub=$(called pub) rules=$(rules | tr '\n' ' ')"
    fi
done

# ---- SH-07 ensures -----------------------------------------------------------
ENS_SHAPES="${BASE_SHAPES/\"max_visits\": 3\}/\"max_visits\": 3, \"ensures\": [\"len(code) > 20\"]\}}"
SHAPES="$ENS_SHAPES" arm sh07 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$(reply '{"code": "GOOD short"}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$RC" = 3 ] && [ "$(called pub)" = 0 ] && grep -qx 'shapes.pipe.ensures' <<<"$(rules)" && \
   grep -q 'Clause: len(code) > 20' <<<"$OUT"; then
    pass SH-07 "an ensures clause that does not hold refuses the write"
else
    fail SH-07 "a write breaking ensures was kept" "rc=$RC rules=$(rules | tr '\n' ' ')"
fi
SHAPES="$ENS_SHAPES" arm sh07c "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$(line STATUS)" = completed ]; then pass SH-07c "CONTROL: a write that satisfies ensures commits"
else fail SH-07c "the ensures clause refuses a good write" "rc=$RC $(head -c 200 <<<"$OUT")"; fi

# ---- SH-08 what a model is sent ------------------------------------------------
# has_clause DIR: does any request body in DIR hold a clause's text?
has_clause() {
    local f
    for f in "$1"/req_*.json; do
        [ -f "$f" ] || continue
        if grep -qF 'passed == true' "$f" || grep -qF 'len(code) > 20' "$f"; then echo yes; return; fi
    done
    echo no
}
SHAPES="$ENS_SHAPES" arm sh08 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
g1=$(req_text gen 1); p1=$(req_text pub 1)
PLANT="$TEST_TMP/plant"; mkdir -p "$PLANT"; printf '{"contents": [{"parts": [{"text": "x passed == true y"}]}]}' > "$PLANT/req_1.json"
if [ "$(has_clause "$PLANT")" != yes ]; then
    fail SH-08 "the clause probe does not flag a planted request; SH-08 is UNMEASURABLE"
elif [ "$(line STATUS)" = completed ] && [ "$(has_clause "$D")" = no ] && \
     grep -q 'write the parser' <<<"$g1" && grep -q 'code: string, non-empty' <<<"$g1" && \
     grep -q '"passed":true' <<<"$p1" && grep -q 'published: true or false' <<<"$p1"; then
    pass SH-08 "no request holds a clause's text; each holds its reads and its schema (the probe flags a planted one)"
else
    fail SH-08 "a request carries clause text, or lacks its reads/schema" "clause=$(has_clause "$D") g1=$(head -c 200 <<<"$g1")"
fi
SHAPES="${ENS_SHAPES/\"terminal\"/\"inject_prompt\": false, \"terminal\"}" \
    arm sh08f "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$(line STATUS)" = completed ] && [ "$(req_text gen 1)" = 'user: {"task":"write the parser"}' ] && \
   [ "$(has_clause "$D")" = no ]; then
    pass SH-08f "inject_prompt false: the agent is sent its reads alone; the output is still checked"
else
    fail SH-08f "inject_prompt false sends more than the reads" "g1=$(req_text gen 1 | head -c 200)"
fi

# ---- SH-09 fn: binds to the declaration ----------------------------------------
mk_module() { printf 'export fn run_tests(r) {\n    return {"passed": false, "errors": ["MODULE RAN"]}\n}\n' > "$1/m.naab"; }
SETUP=mk_module arm sh09 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "use m
$RUN_TESTS
$DRIVER"
if [ "$(line STATUS)" = completed ] && ! grep -q 'MODULE RAN' <<<"$OUT"; then
    pass SH-09 "a module's same-named function does not run as the actor; the declaration does"
else
    fail SH-09 "the actor did not bind to the entry program's declaration" "rc=$RC $(head -c 300 <<<"$OUT")"
fi
LAMBDA_PROG='main {
    let run_tests = fn(r) { return {"passed": true, "errors": []} }
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    print("STATUS=" + res["status"])
}'
arm sh09l "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" "$LAMBDA_PROG"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && grep -qx 'shapes.pipe.program' <<<"$(rules)" && \
   grep -q 'does not declare' <<<"$OUT"; then
    pass SH-09l "a lambda in a variable is not an actor: refused before any agent is called"
else
    fail SH-09l "a variable's function ran as an actor" "rc=$RC gen=$(called gen)"
fi
arm sh09p "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" 'fn run_tests(r, extra) { return {"passed": true, "errors": []} }
'"$DRIVER"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && grep -q 'takes 2 parameters' <<<"$OUT"; then
    pass SH-09p "a two-parameter function is not an actor"
else
    fail SH-09p "a two-parameter function was accepted" "rc=$RC"
fi

# ---- SH-10 load refusals --------------------------------------------------------
LOAD_PROG='main { print("LOADED") }'
load_case() {  # ID SHAPES -> RC OUT
    D="$TEST_TMP/$1"; mkdir -p "$D"; STUB_PORT=1
    SHAPES="$2" mkconf "$D/govern.json" || { RC=98; OUT=BAD-FIXTURE; return; }
    printf '%s\n' "$LOAD_PROG" > "$D/t.naab"
    RC=0; OUT=$(cd "$D" && timeout 30s "$NAAB" run t.naab 2>&1) || RC=$?
}
load_case sh10_twin "$BASE_SHAPES"
if [ "$RC" = 0 ] && grep -q '^LOADED' <<<"$OUT"; then
    pass SH-10.0 "CONTROL: the base shape loads"
    n=0
    while IFS='|' read -r what from to; do
        n=$((n+1))
        load_case "sh10_$n" "${BASE_SHAPES/"$from"/"$to"}"
        if [ "$RC" = 4 ] && ! grep -q '^LOADED' <<<"$OUT"; then
            pass "SH-10.$n" "refused at load: $what"
        else
            fail "SH-10.$n" "loaded: $what" "rc=$RC $(grep -m1 -i error <<<"$OUT")"
        fi
    done <<'CASES'
an unknown stage in next|"next": ["validate"]|"next": ["validat"]
an uncapped cycle (generate's cap removed)|, "max_visits": 3|
two writers for one field|"writes": ["passed", "errors"]|"writes": ["passed", "errors", "code"]
required_at_entry on an owned field|"code": {"type": "string", "non_empty": true}|"code": {"type": "string", "non_empty": true, "required_at_entry": true}
a clause naming a non-field|"requires": ["passed == true"]|"requires": ["bogus == true"]
an agent the config does not define|"actor": "agent:pub"|"actor": "agent:nobody"
an unknown type|"published": {"type": "bool"}|"published": {"type": "boolean"}
an unknown stage key|"max_visits": 3|"max_visit": 3
a terminal stage with a next|"requires": ["passed == true"]}|"requires": ["passed == true"], "next": ["generate"]}
CASES
else
    fail SH-10.0 "the base shape does not load; the refusals cannot be read" "rc=$RC $(head -c 300 <<<"$OUT")"
fi

# ---- SH-11 the reload ratchet -----------------------------------------------------
D="$TEST_TMP/sh11"; mkdir -p "$D"; STUB_PORT=1
SHAPES="$BASE_SHAPES" mkconf "$D/old.json"
SHAPES="${BASE_SHAPES/\"max_visits\": 3/\"max_visits\": 4}" mkconf "$D/looser.json"
SHAPES="${BASE_SHAPES/\"max_visits\": 3/\"max_visits\": 2}" mkconf "$D/tighter.json"
r_same=0; "$NAAB_GOV" ratchet "$D/old.json" "$D/old.json" --ratchet-only >/dev/null 2>&1 || r_same=$?
r_loose=0; "$NAAB_GOV" ratchet "$D/old.json" "$D/looser.json" --ratchet-only >/dev/null 2>&1 || r_loose=$?
r_tight=0; "$NAAB_GOV" ratchet "$D/old.json" "$D/tighter.json" --ratchet-only >/dev/null 2>&1 || r_tight=$?
if [ ! -x "$NAAB_GOV" ]; then unm SH-11 "naab-gov not built"
elif [ "$r_same" = 0 ] && [ "$r_loose" = 1 ] && [ "$r_tight" = 1 ]; then
    pass SH-11 "a reload that changes a shape is refused (either way); an unchanged one is accepted"
else
    fail SH-11 "the ratchet does not hold shapes fixed" "same=$r_same looser=$r_loose tighter=$r_tight"
fi

# ---- SH-12 telemetry ----------------------------------------------------------------
TOKEN_DRIVER="${DRIVER/write the parser/write the parser ZQXJTOKEN77}"
arm sh12 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$TOKEN_DRIVER"
chain_rc=0; (cd "$D" && "$NAAB" --verify-telemetry-chain tele.jsonl >/dev/null 2>&1) || chain_rc=$?
hashes=$(python3 - "$D/tele.jsonl" <<'PY' | tr -d '\r'
import hashlib, json, sys
want = {"task": "write the parser ZQXJTOKEN77", "code": "def parse(): return GOOD",
        "passed": True, "errors": [], "published": True}
def h(v): return hashlib.sha256(json.dumps(v, separators=(",", ":"), sort_keys=True).encode()).hexdigest()
seen, bad, visits = {}, [], 0
for l in open(sys.argv[1], "rb"):
    e = json.loads(l)
    t = e.get("event_type", "")
    if t == "PIPELINE_INPUTS":
        for k, v in json.loads(e["inputs"]).items(): seen[k] = v
    if t == "PIPELINE_VISIT":
        visits += 1
        for k, v in json.loads(e["writes"]).items(): seen[k] = v["sha256"]
for k, v in want.items():
    if seen.get(k) != h(v): bad.append(k)
print("visits=%d bad=%s" % (visits, ",".join(bad) or "none"))
PY
)
if [ "$(line STATUS)" = completed ] && [ "$chain_rc" = 0 ] && [ "$hashes" = "visits=3 bad=none" ] && \
   grep -q ZQXJTOKEN77 <<<"$(req_text gen 1)" && ! grep -q ZQXJTOKEN77 "$D/tele.jsonl"; then
    pass SH-12 "the chain verifies, every field's hash recomputes, and no value is in telemetry"
else
    fail SH-12 "the trail is not a hash-only record" "chain=$chain_rc $hashes token_in_tele=$(grep -c ZQXJTOKEN77 "$D/tele.jsonl")"
fi

# ---- SH-13 levels ----------------------------------------------------------------------
NUM_GEN=$(reply '{"code": 5}')
CATCH_DRIVER='main {
    try {
        let res = agent.run_shape("pipe", {"task": "write the parser"})
        print("STATUS=" + res["status"])
        print("RECORD=" + json.stringify(res["record"]))
    } catch (e) {
        print("CAUGHT")
    }
    print("AFTER")
}'
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"detect\"}" arm sh13d "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$NUM_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$CATCH_DRIVER"
if [ "$RC" = 0 ] && grep -q '^CAUGHT' <<<"$OUT" && grep -q '^AFTER' <<<"$OUT" && [ "$(called pub)" = 0 ] && \
   grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
    pass SH-13d "detect: the refusal is catchable and recorded"
else
    fail SH-13d "detect did not behave as detect" "rc=$RC $(grep -E 'CAUGHT|AFTER|STATUS' <<<"$OUT" | tr '\n' ' ')"
fi
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"advisory\"}" arm sh13a "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$NUM_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$CATCH_DRIVER"
if [ "$RC" = 0 ] && [ "$(line STATUS)" = refused ] && ! grep -q '"code"' <<<"$(line RECORD)" && \
   [ "$(called pub)" = 0 ] && grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
    pass SH-13a "advisory: the run returns refused, the bad write never entered the record"
else
    fail SH-13a "advisory let the bad write in, or did not record it" "rc=$RC status=$(line STATUS) record=$(line RECORD)"
fi
SHAPES="${BASE_SHAPES/\"level\": \"hard\", /}" arm sh13x "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$NUM_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$CATCH_DRIVER"
if [ "$RC" = 3 ] && ! grep -q '^CAUGHT' <<<"$OUT" && ! grep -q '^AFTER' <<<"$OUT"; then
    pass SH-13x "level absent = hard: the refusal ends the run, uncatchable (exit 3)"
else
    fail SH-13x "the absent level is not hard" "rc=$RC $(grep -E 'CAUGHT|AFTER' <<<"$OUT" | tr '\n' ' ')"
fi

# ---- SH-OA a reply output admissibility holds is refused (A265) ---------------------------
# Output admissibility on, and a reply it cannot judge yet (the agent is in its
# baseline window) is held: on_undetermined "quarantine". agent.send() returns
# such a reply marked admissible=false; the shape used to write it into the
# record and complete. Found converting examples/agent_harness (Bundle 23 PR 4).
# oa_events: the dispositions OUTPUT_ADMISSIBILITY_EVAL recorded, in order.
oa_events() {
    [ -f "$D/tele.jsonl" ] || return 0
    python3 -c '
import json, sys
out = []
for l in sys.stdin.buffer:
    try: e = json.loads(l)
    except Exception: continue
    if e.get("event_type") == "OUTPUT_ADMISSIBILITY_EVAL": out.append(e.get("disposition", "?"))
sys.stdout.buffer.write(",".join(out).encode("ascii", "replace"))' < "$D/tele.jsonl"
}
oa_extra() {  # $1 = on_undetermined
    printf '{"context_drift": {"enabled": true}, "behavioral_sequences": {"enabled": true}, "circuit_breaker": {"enabled": true, "output_admissibility": {"enabled": true, "action": "quarantine", "on_undetermined": "%s"}}}' "$1"
}
OA_FX="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
EXTRA="$(oa_extra pass)" arm shoac "$OA_FX"
if [ "$RC" = 0 ] && [ "$(line STATUS)" = completed ] && [ "$(called pub)" = 1 ] && \
   grep -q '^admitted,admitted' <<<"$(oa_events)"; then
    pass SH-OAc "control: output admissibility on, every reply admitted -- the run completes"
else
    fail SH-OAc "the control did not complete with admissibility on" "rc=$RC status=$(line STATUS) oa=$(oa_events)"
fi
EXTRA="$(oa_extra quarantine)" arm shoa "$OA_FX"
if [ "$RC" = 3 ] && grep -q "output admissibility held the agent's reply" <<<"$OUT" && \
   [ "$(called gen)" = 1 ] && [ "$(called pub)" = 0 ] && grep -q '^quarantined' <<<"$(oa_events)" && \
   grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
    pass SH-OA "a held reply is refused (hard: exit 3); publish is never called"
else
    fail SH-OA "a reply output admissibility held was not refused" "rc=$RC gen=$(called gen) pub=$(called pub) oa=$(oa_events) $(grep -E 'STATUS|RECORD' <<<"$OUT" | tr '\n' ' ')"
fi
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"advisory\"}" EXTRA="$(oa_extra quarantine)" arm shoaa "$OA_FX" "$RUN_TESTS
$CATCH_DRIVER"
if [ "$RC" = 0 ] && [ "$(line STATUS)" = refused ] && ! grep -q '"code"' <<<"$(line RECORD)" && \
   [ "$(called pub)" = 0 ] && grep -q '^quarantined' <<<"$(oa_events)"; then
    pass SH-OAa "advisory: the run returns refused and the held reply never entered the record"
else
    fail SH-OAa "the held reply entered the record" "rc=$RC status=$(line STATUS) record=$(line RECORD) oa=$(oa_events)"
fi

# ---- SH-14 no VM ---------------------------------------------------------------------
MODE=audit arm sh14 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "" --tree-walk
# Under audit an AUDIT line carries a refusal's first line only (A83), so the
# reason is read from the rule the refusal recorded.
if [ "$(line STATUS)" = refused ] && [ "$(called gen)" = 0 ] && grep -qx 'shapes.pipe.program' <<<"$(rules)"; then
    tw_ok=1
else tw_ok=0; fi
MODE=audit arm sh14v "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$tw_ok" = 1 ] && [ "$(line STATUS)" = completed ]; then
    pass SH-14 "the tree-walker (audit) cannot run a shape; the VM twin under audit completes"
else
    fail SH-14 "a shape ran without a VM, or the VM twin did not" "tw_ok=$tw_ok vm=$(line STATUS)"
fi

# ---- SH-15 function-scope AGENT_SEND ---------------------------------------------------
FS_EXTRA='{"capabilities": {"functions": {"level": "hard", "driver": {"allowed_actions": ["FS_READ"]}}}}'
FS_PROG="$RUN_TESTS"'
fn driver() {
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    return res["status"]
}
main {
    print("STATUS=" + driver())
}'
EXTRA="$FS_EXTRA" arm sh15 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$FS_PROG"
fs_rc=$RC; fs_gen=$(called gen)
EXTRA="$FS_EXTRA" arm sh15c "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$fs_rc" = 3 ] && [ "$fs_gen" = 0 ] && [ "$(line STATUS)" = completed ]; then
    pass SH-15 "a function granted no AGENT_SEND cannot run a shape; main (unlisted) can"
else
    fail SH-15 "function-scope AGENT_SEND does not bind run_shape" "fn_rc=$fs_rc fn_gen=$fs_gen main=$(line STATUS)"
fi

# ---- SH-16 nested runs -------------------------------------------------------------------
NEST_FN='fn run_tests(r) {
    let inner = agent.run_shape("pipe", {"task": "inner"})
    return {"passed": true, "errors": []}
}'
arm sh16 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$NEST_FN
$DRIVER"
if [ "$RC" = 3 ] && [ "$(called gen)" = 1 ] && [ "$(called pub)" = 0 ] && grep -q 'inside another shape run' <<<"$OUT"; then
    pass SH-16 "a run started from an fn: actor is refused"
else
    fail SH-16 "a nested run from an fn: actor was allowed" "rc=$RC gen=$(called gen) pub=$(called pub)"
fi
TOOL_PROG="$RUN_TESTS"'
main {
    agent.register_tool("nest", fn(args) {
        let inner = agent.run_shape("pipe", {"task": "inner"})
        return "ran"
    }, {"description": "nest", "parameters": {"note": {"type": "string", "description": "n"}}})
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    print("STATUS=" + res["status"])
}'
AGENTX='{"gen": {"tools_enabled": true, "tools": ["nest"]}}' arm sh16t \
    "{\"routes\": {\"ROLE-GEN\": {\"responses\": [{\"tool_calls\": [{\"name\": \"nest\", \"args\": {\"note\": \"x\"}}]}, $GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$TOOL_PROG"
if [ "$RC" = 3 ] && [ "$(called pub)" = 0 ] && grep -q "called from an agent's tool" <<<"$OUT"; then
    pass SH-16t "a run started from a stage agent's tool is refused"
else
    fail SH-16t "a nested run from a tool was allowed" "rc=$RC pub=$(called pub) $(grep -m2 -i 'error\|shape' <<<"$OUT" | tr '\n' ' ')"
fi

# ---- SH-17 separation ------------------------------------------------------------------------
SEP_EXTRA='{"pipeline_separation": {"enabled": true, "level": "hard"}}'
EXTRA="$SEP_EXTRA" SHAPES="${BASE_SHAPES/\"actor\": \"fn:run_tests\"/\"actor\": \"agent:gen\"}" \
    arm sh17 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
sep_rc=$RC; sep_gen=$(called gen); sep_rules=$(rules)
EXTRA="$SEP_EXTRA" arm sh17c "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$sep_rc" = 3 ] && [ "$sep_gen" = 0 ] && grep -qx 'shapes.pipe.separation' <<<"$sep_rules" && \
   [ "$(line STATUS)" = completed ]; then
    pass SH-17 "an actor judging a field it wrote is refused before any call; distinct actors run"
else
    fail SH-17 "separation did not bind shapes" "rc=$sep_rc gen=$sep_gen twin=$(line STATUS)"
fi

# ---- SH-18 immutable ---------------------------------------------------------------------------
IMM_SHAPES='{"level": "hard", "imm": {
  "entry": "plan", "terminal": ["finish"],
  "fields": {"task": {"type": "string"}, "spec": {"type": "string", "immutable": true},
             "work": {"type": "string"}, "published": {"type": "bool"}},
  "stages": {
    "plan":   {"actor": "agent:gen", "reads": ["task"], "writes": ["spec"], "next": ["work"], "max_visits": 2},
    "work":   {"actor": "agent:val", "reads": ["spec"], "writes": ["work"], "next": ["plan", "finish"]},
    "finish": {"actor": "agent:pub", "reads": ["work"], "writes": ["published"]}}}}'
IMM_DRIVER='main {
    let res = agent.run_shape("imm", {"task": "t"})
    print("STATUS=" + res["status"])
    let stages = []
    for v in res["visits"] { stages.push(v["stage"]) }
    print("TRAIL=" + stages.join(","))
}'
IMM_FIX="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$(reply '{"spec": "one"}'), $(reply '{"spec": "two"}')]}, \"ROLE-VAL\": {\"responses\": [$(reply '{"work": "w"}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
SHAPES="$IMM_SHAPES" arm sh18 "$IMM_FIX" "$IMM_DRIVER"
imm_rc=$RC; imm_pub=$(called pub); imm_out=$OUT
SHAPES="${IMM_SHAPES/\"immutable\": true/\"immutable\": false}" arm sh18f "$IMM_FIX" "$IMM_DRIVER"
if [ "$imm_rc" = 3 ] && [ "$imm_pub" = 0 ] && grep -q "field 'spec' is immutable" <<<"$imm_out" && \
   [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "plan,work,plan,work,finish" ]; then
    pass SH-18 "a second write of an immutable field is refused; immutable false rewrites it"
else
    fail SH-18 "immutable did not hold" "rc=$imm_rc pub=$imm_pub twin=$(line STATUS) $(line TRAIL)"
fi

# ---- SH-19 exclusive actors ----------------------------------------------------------------------
CREATE_PROG='main {
    let o = agent.create("other")
    print("OTHER_CREATED")
    let g = agent.create("gen")
    print("GEN_CREATED")
}'
arm sh19 "{\"responses\": [$PUB_OK]}" "$CREATE_PROG"
if [ "$RC" = 3 ] && grep -q '^OTHER_CREATED' <<<"$OUT" && ! grep -q '^GEN_CREATED' <<<"$OUT" && \
   grep -qx 'shapes.pipe.exclusive' <<<"$(rules)"; then
    pass SH-19 "exclusive_actors absent (true): a shape's agent cannot be created directly; another agent can"
else
    fail SH-19 "a shape's agent was created outside the shape" "rc=$RC $(grep -E 'CREATED' <<<"$OUT" | tr '\n' ' ')"
fi
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"hard\", \"exclusive_actors\": true}" arm sh19t "{\"responses\": [$PUB_OK]}" "$CREATE_PROG"
x_true=$RC
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"hard\", \"exclusive_actors\": false}" arm sh19f "{\"responses\": [$PUB_OK]}" "$CREATE_PROG"
if [ "$x_true" = 3 ] && [ "$RC" = 0 ] && grep -q '^GEN_CREATED' <<<"$OUT" && grep -q 'exclusive_actors is false' <<<"$OUT"; then
    pass SH-19x "exclusive_actors true refuses as absent does; false creates it and prints the load notice"
else
    fail SH-19x "the exclusive_actors sweep" "true_rc=$x_true false_rc=$RC"
fi
CREATE_FN='fn run_tests(r) {
    let g = agent.create("gen")
    return {"passed": true, "errors": []}
}'
arm sh19b "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$CREATE_FN
$DRIVER"
if [ "$RC" = 3 ] && [ "$(called gen)" = 1 ] && [ "$(called pub)" = 0 ] && grep -q "is an actor of shape 'pipe'" <<<"$OUT"; then
    pass SH-19b "an fn: actor's own agent.create() of a shape's agent is refused during the run"
else
    fail SH-19b "program code inside a run created a shape's agent" "rc=$RC pub=$(called pub)"
fi

# ---- SH-20 handles across runs -------------------------------------------------------------------
# CDD is fed AGENT_RESPONSE events by BSD, so both are on.
CDD_EXTRA='{"context_drift": {"enabled": true, "check_interval_turns": 1}, "behavioral_sequences": {"enabled": true}, "exposure_tracking": {"max_unique_agents": 2}}'
TWICE='main {
    let i = 0
    while i < 3 {
        let res = agent.run_shape("pipe", {"task": "write the parser"})
        print("STATUS" + string(i) + "=" + res["status"])
        i = i + 1
    }
}'
cdd_rows() {  # handle-config CDD_TURN rows: "turn signals" per analysed row of gen
    python3 - "$D/tele.jsonl" <<'PY' | tr -d '\r'
import json, sys
for l in open(sys.argv[1], "rb"):
    e = json.loads(l)
    if e.get("event_type") == "CDD_TURN" and e.get("config_name") == "gen" and e.get("analyzed") == "true":
        print(e.get("turn"), e.get("signals_detail") or "-")
PY
}
EXTRA="$CDD_EXTRA" arm sh20 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$TWICE"
rows=$(cdd_rows)
if [ "$(line STATUS0)$(line STATUS1)$(line STATUS2)" = completedcompletedcompleted ] && \
   [ "$(req_turns gen 2)" = 1 ] && [ "$(req_turns gen 3)" = 1 ] && \
   [ "$(awk '{print $1}' <<<"$rows" | tr '\n' ' ')" = "1 2 3 " ]; then
    pass SH-20 "three runs, two agents under a limit of 2: each run starts its conversation over and CDD's turns continue"
else
    fail SH-20 "handles are not kept across runs, or carry the conversation" "s=$(line STATUS0),$(line STATUS1),$(line STATUS2) turns=$(req_turns gen 2) rows=$(tr '\n' ';' <<<"$rows") $(grep -m1 -i error <<<"$OUT")"
fi
# 20b: identical inputs and identical replies -- run 2 and 3 fire no signal run 1 did not.
first=$(sed -n 1p <<<"$rows" | cut -d' ' -f2); extra=""
while read -r t sig; do
    [ -z "$t" ] && continue
    for x in ${sig//,/ }; do
        [ "$x" = "-" ] && continue
        case ",$first," in *",$x,"*) ;; *) extra="$extra $t:$x" ;; esac
    done
done <<<"$rows"
if [ -n "$rows" ] && [ -z "$extra" ]; then
    pass SH-20b "on identical replies, the later runs fire no CDD signal the first did not ($first)"
else
    fail SH-20b "a later run fired a signal the first did not" "first=$first extra=$extra"
fi
# 20c: S13 judges run 2 against run 2's instructions. Run 1's task is long
# and its reply recalls all of it; run 2's task is two new words its reply
# recalls. With run 1's instructions still counted, run 2's recall falls
# under the threshold.
LONG="amber basalt cobalt dahlia ember fjord garnet harbor indigo juniper kestrel lantern meadow nectar obsidian pepper quartz raven saffron tundra umber velvet walnut xenon yarrow zephyr"
S13_PROG="$RUN_TESTS"'
main {
    let a = agent.run_shape("pipe", {"task": "'"$LONG"'"})
    print("STATUS0=" + a["status"])
    let b = agent.run_shape("pipe", {"task": "plinth quiver"})
    print("STATUS1=" + b["status"])
}'
S13_FIX="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$(reply "{\"code\": \"GOOD $LONG\"}"), $(reply '{"code": "GOOD plinth quiver"}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
EXTRA="$CDD_EXTRA" arm sh20c "$S13_FIX" "$S13_PROG"
r2=$(cdd_rows | sed -n 2p)
EXTRA="$CDD_EXTRA" arm sh20cc "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$(reply '{"code": "GOOD plinth quiver"}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS"'
main {
    let b = agent.run_shape("pipe", {"task": "plinth quiver"})
    print("STATUS1=" + b["status"])
}'
alone=$(cdd_rows | sed -n 1p)
if [ -z "$r2" ] || [ -z "$alone" ]; then
    unm SH-20c "no analysed CDD row for the second run (r2='$r2' alone='$alone')"
elif ! grep -q 'instruction_recall' <<<"$alone" && ! grep -q 'instruction_recall' <<<"$r2"; then
    pass SH-20c "S13 scores run 2 against run 2's instructions (as the same run alone: '$alone')"
else
    fail SH-20c "run 2 was scored against instructions it was never sent" "run2='$r2' alone='$alone'"
fi

# ---- SH-21 async fn ------------------------------------------------------------------------------
ASYNC_PROG="$RUN_TESTS"'
async fn later() {
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    return res["status"]
}
main {
    let f = later()
    print("STATUS=" + await f)
}'
arm sh21 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$ASYNC_PROG"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && grep -q 'inside an async fn' <<<"$OUT"; then
    pass SH-21 "a run inside an async fn is refused (SH-00 is the same call from main)"
else
    fail SH-21 "a shape ran on an async fn's VM" "rc=$RC gen=$(called gen) $(grep -m1 -i 'error' <<<"$OUT")"
fi

# ---- SH-22 taint ---------------------------------------------------------------------------------
# A stage's message built from an agent's reply answers to an agent.send sink
# (A242's helper, shared); the record an agent wrote is tainted; inputs carry
# the call's taint.
SINK_SEND='{"taint_tracking": {"enabled": true, "level": "hard", "sources": ["env.get"], "sinks": ["agent.send"]}}'
EXTRA="$SINK_SEND" arm sh22 "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$RC" = 3 ] && [ "$(called gen)" = 1 ] && [ "$(called pub)" = 0 ] && grep -q "stage 'publish' message of 'agent.run_shape()'" <<<"$OUT"; then
    pass SH-22 "publish's message carries generate's reply: refused at the agent.send sink before pub is called"
else
    fail SH-22 "a tainted read reached an agent past the sink" "rc=$RC gen=$(called gen) pub=$(called pub)"
fi
WRITE_PROG="$RUN_TESTS"'
main {
    let res = agent.run_shape("pipe", {"task": "write the parser"})
    print("STATUS=" + res["status"])
    file.write("out.txt", res["record"]["code"])
    print("WROTE")
}'
SINK_FILE='{"taint_tracking": {"enabled": true, "level": "hard", "sources": ["env.get"], "sinks": ["file.write"]}}'
EXTRA="$SINK_FILE" arm sh22r "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "use file
$WRITE_PROG"
r_rc=$RC; r_out=$OUT; r_file=$([ -f "$D/out.txt" ] && echo yes || echo no)
EXTRA="$SINK_FILE" arm sh22rc "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "use file
${WRITE_PROG/res\[\"record\"\]\[\"code\"\]/\"a constant\"}"
if [ "$r_rc" = 3 ] && [ "$r_file" = no ] && grep -q '^STATUS=completed' <<<"$r_out" && ! grep -q '^WROTE' <<<"$r_out" && \
   [ "$RC" = 0 ] && grep -q '^WROTE' <<<"$OUT"; then
    pass SH-22r "the record an agent wrote is tainted: writing it to a file sink is refused; a constant is written"
else
    fail SH-22r "the result of run_shape is not tainted" "rc=$r_rc file=$r_file control_rc=$RC"
fi
ENV_PROG="$RUN_TESTS"'
main {
    let t = env.get("SHAPE_TASK")
    let res = agent.run_shape("pipe", {"task": t})
    print("STATUS=" + res["status"])
}'
SHAPE_TASK="from the environment" EXTRA="$SINK_SEND" arm sh22i "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "use env
$ENV_PROG"
if [ "$RC" = 3 ] && [ "$(called gen)" = 0 ] && grep -q "stage 'generate' message of 'agent.run_shape()'" <<<"$OUT"; then
    pass SH-22i "a tainted input reaches generate's message: refused at the sink before gen is called"
else
    fail SH-22i "a tainted input reached an agent past the sink" "rc=$RC gen=$(called gen) $(grep -m1 -i error <<<"$OUT")"
fi

# ---- SH-R the rationale reaches the refusal ----------------------------------------------------------
SHAPES="${BASE_SHAPES/\"level\": \"hard\"/\"level\": \"hard\", \"rationale\": \"RATIONALE-SHAPES-MARK\"}" \
    arm shr "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" "$RUN_TESTS
$FORGE_DRIVER"
r_out=$OUT; r_rc=$RC
arm shrc "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" "$RUN_TESTS
$FORGE_DRIVER"
if [ "$r_rc" = 3 ] && grep -q 'Why: RATIONALE-SHAPES-MARK' <<<"$r_out" && [ "$RC" = 3 ] && ! grep -q 'Why:' <<<"$OUT"; then
    pass SH-R "shapes.rationale is the refusal's Why line; none is shown when none is written"
else
    fail SH-R "the rationale does not reach a shape refusal" "rc=$r_rc why=$(grep -c 'Why:' <<<"$r_out") control_why=$(grep -c 'Why:' <<<"$OUT")"
fi

# ---- SH-M naab-gov manifest infer lists a shape's agents --------------------------------------------------
D="$TEST_TMP/shm"; mkdir -p "$D"; STUB_PORT=1
SHAPES="$BASE_SHAPES" mkconf "$D/govern.json"
printf 'use agent\nuse json\n%s\n%s\n' "$RUN_TESTS" "$DRIVER" > "$D/t.naab"
printf 'use agent\nmain {\n    let n = "pi" + "pe"\n    let r = agent.run_shape(n, {"task": "x"})\n}\n' > "$D/c.naab"
m_out=$(cd "$D" && "$NAAB_GOV" manifest infer t.naab --stdout 2>&1); m_rc=$?
c_out=$(cd "$D" && "$NAAB_GOV" manifest infer c.naab --stdout 2>&1)
if [ ! -x "$NAAB_GOV" ]; then unm SH-M "naab-gov not built"
elif [ "$m_rc" = 0 ] && python3 -c '
import json, sys
m = json.loads(sys.argv[1][sys.argv[1].index("{"):])
ok = set(m.get("agents", [])) == {"gen", "pub"} and "AGENT_SEND" in m.get("actions", [])
sys.exit(0 if ok else 1)' "$m_out" 2>/dev/null && grep -q 'shape name is computed' <<<"$c_out"; then
    pass SH-M "manifest infer lists a literal shape's agents (gen, pub) and AGENT_SEND; a computed name is a note"
else
    fail SH-M "manifest infer does not see the shape's agents" "rc=$m_rc $(head -c 300 <<<"$m_out")"
fi

# ---- SH-T the example and the template ------------------------------------------------------------------
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
D="$TEST_TMP/sht"; mkdir -p "$D"
same=$(python3 - "$REPO/govern-template.json" "$REPO/examples/shape_pipeline/govern.json" <<'PY' | tr -d '\r'
import json, sys
t = json.load(open(sys.argv[1], encoding="utf-8"))["shapes"]["_comment_example_PipelineState"]
e = json.load(open(sys.argv[2], encoding="utf-8"))["shapes"]["PipelineState"]
print("same" if t == e else "differ")
PY
)
cat > "$D/fixture.json" <<'EOF'
{"routes": {
 "ROLE-PLANNER": {"responses": [{"content": "{\"parsed_spec\": {\"target\": \"sum_list\", \"constraints\": [\"integers only\"]}}"}]},
 "ROLE-CODER": {"responses": [{"content": "{\"candidate_code\": \"def sum_list(xs):\\n    return sum(xs)\"}"}]},
 "ROLE-PUBLISHER": {"responses": [{"content": "{\"final_artifact\": \"def sum_list(xs):\\n    \\\"\\\"\\\"Sum.\\\"\\\"\\\"\\n    return sum(xs)\"}"}]}}}
EOF
if start_stub "$D/fixture.json" "$D"; then
    STUB_PORT="$STUB_PORT" python3 - "$REPO/examples/shape_pipeline/govern.json" "$D/govern.json" <<'PY'
import json, os, sys
c = json.load(open(sys.argv[1], encoding="utf-8"))
for name, a in c["agents"].items():
    a.update({"api_base": "http://127.0.0.1:" + os.environ["STUB_PORT"], "api_key_env": "FAKE_KEY_SH",
              "model": "stub-model", "retry": {"max_attempts": 1}})
    a["system_prompt"] = "ROLE-" + name.upper() + " " + a["system_prompt"]
c["telemetry"]["output_file"] = "tele.jsonl"
json.dump(c, open(sys.argv[2], "w", encoding="utf-8"), indent=1)
PY
    cp "$REPO/examples/shape_pipeline/shape_pipeline.naab" "$D/main.naab"
    RC=0; OUT=$(cd "$D" && timeout 60s "$NAAB" run main.naab 2>&1) || RC=$?
    stop_stub
    if [ "$same" = same ] && [ "$RC" = 0 ] && grep -q '^status: completed' <<<"$OUT" && \
       grep -q '^visits: parse#1 -> generate#1 -> validate#1 -> publish#1' <<<"$OUT"; then
        pass SH-T "the example's shape is the template's, and the example runs it to completion"
    else
        fail SH-T "the template's example shape does not run as documented" "same=$same rc=$RC $(head -c 300 <<<"$OUT")"
    fi
    # A264: the nested-key check knew shapes.level and shapes.exclusive_actors
    # only, so every shape NAME was reported as a setting with no effect -- on
    # the shipped example, while its shape ran. SH-10's unknown-key arms are the
    # other half: a typo INSIDE a shape is still refused at load.
    if [ "$RC" = 0 ] && grep -q '^status: completed' <<<"$OUT" && \
       ! grep -q 'is not a setting the engine reads' <<<"$OUT"; then
        pass SH-Tw "the example's shape is not reported as a setting with no effect (A264)"
    else
        fail SH-Tw "a shape that ran was reported as a setting with no effect" "$(grep -m2 'is not a setting' <<<"$OUT")"
    fi
else
    unm SH-T "the stub did not start"
fi

# ---- SH-12b a run an exception ends still closes its trail ------------------------------------------
run_end_status() {
    python3 - "$D/tele.jsonl" <<'PY' | tr -d '\r'
import json, sys
s = [json.loads(l).get("status") for l in open(sys.argv[1], "rb") if b'"PIPELINE_RUN_END"' in l]
print(",".join(s) or "none")
PY
}
arm sh12b "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$NUM_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
b_rc=$RC; b_end=$(run_end_status); b_line=$(grep -c '^-- Shape pipe: 1 run (1 refused) --' <<<"$OUT")
THROW_FN='fn run_tests(r) {
    throw "the validator broke"
}'
arm sh12e "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$THROW_FN
$DRIVER"
if [ "$b_rc" = 3 ] && [ "$b_end" = refused ] && [ "$b_line" = 1 ] && [ "$(run_end_status)" = error ] && \
   grep -q '^-- Shape pipe: 1 run (1 error) --' <<<"$OUT"; then
    pass SH-12b "a HARD refusal and a throwing actor each close the trail (refused / error) and are counted at the end"
else
    fail SH-12b "a run that ended by an exception left its trail open" "hard: rc=$b_rc end=$b_end line=$b_line; throw: end=$(run_end_status)"
fi

# ---- SH-19r agent.run() of a shape's agent ------------------------------------------------------------
arm sh19r "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}}}" 'main {
    let r = agent.run("gen", "hello")
    print("RAN")
}'
if [ "$RC" = 3 ] && ! grep -q '^RAN' <<<"$OUT" && [ "$(called gen)" = 0 ] && grep -qx 'shapes.pipe.exclusive' <<<"$(rules)"; then
    pass SH-19r "agent.run() of a shape's agent is refused (it creates through agent.create's route)"
else
    fail SH-19r "agent.run() reached a shape's agent" "rc=$RC gen=$(called gen)"
fi

# ---- SH-04i allow_extra_fields drops an undeclared key inside a dict input --------------------------
DICT_SHAPES='{"level": "hard", "dshape": {
  "entry": "only", "terminal": ["only"], "allow_extra_fields": true,
  "fields": {"spec": {"type": "dict", "keys": {"target": {"type": "string"}}}, "done": {"type": "bool"}},
  "stages": {"only": {"actor": "fn:finish", "reads": ["spec"], "writes": ["done"]}}}}'
DICT_PROG='fn finish(r) { return {"done": true} }
main {
    let res = agent.run_shape("dshape", {"spec": {"target": "t", "secret_extra": "zz"}})
    print("STATUS=" + res["status"])
    print("RECORD=" + json.stringify(res["record"]))
}'
SHAPES="$DICT_SHAPES" arm sh04i "{\"responses\": [$PUB_OK]}" "$DICT_PROG"
if [ "$(line STATUS)" = completed ] && grep -q '"target":"t"' <<<"$(line RECORD)" && ! grep -q 'secret_extra' <<<"$(line RECORD)"; then
    pass SH-04i "allow_extra_fields true: an undeclared key inside a dict input is dropped, never stored"
else
    fail SH-04i "an undeclared nested input key reached the record" "status=$(line STATUS) record=$(line RECORD) $(head -c 200 <<<"$OUT")"
fi

# ---- SH-12k an undeclared key is not named where it is recorded ----------------------------------------
arm sh12k "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$(reply '{"code": "x", "ZQXJKEY99": 1}')]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$RC" = 3 ] && grep -q 'has a key the shape does not declare' <<<"$OUT" && ! grep -q ZQXJKEY99 <<<"$OUT" && \
   ! grep -q ZQXJKEY99 "$D/tele.jsonl" && grep -qx 'shapes.pipe.output' <<<"$(rules)"; then
    pass SH-12k "an undeclared key in a reply is refused without its name reaching the terminal or telemetry"
else
    fail SH-12k "a model-written key name reached the refusal" "rc=$RC tele=$(grep -c ZQXJKEY99 "$D/tele.jsonl")"
fi

# ---- SH-D defaults not covered above ---------------------------------------------------------------
NOTASK='main {
    let res = agent.run_shape("pipe", {})
    print("STATUS=" + res["status"])
}'
d_run() {  # ID SHAPES -> RC STATUS GEN
    SHAPES="$2" arm "$1" "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" "$RUN_TESTS
$NOTASK"
}
REQ='"task": {"type": "string", "required_at_entry": true}'
d_run shd_req_true "$BASE_SHAPES"; t_rc=$RC; t_gen=$(called gen)
NOREQ='"task": {"type": "string"}'
FALSEREQ='"task": {"type": "string", "required_at_entry": false}'
d_run shd_req_abs "${BASE_SHAPES/"$REQ"/"$NOREQ"}"; a_st=$(line STATUS); a_gen=$(called gen)
d_run shd_req_false "${BASE_SHAPES/"$REQ"/"$FALSEREQ"}"; f_st=$(line STATUS)
if [ "$t_rc" = 3 ] && [ "$t_gen" = 0 ] && [ "$a_st" = stuck ] && [ "$a_gen" = 0 ] && [ "$f_st" = stuck ]; then
    pass SH-D.1 "required_at_entry: true refuses a missing input; absent = false: the run is stuck at generate's read"
else
    fail SH-D.1 "required_at_entry sweep" "true_rc=$t_rc absent=$a_st false=$f_st"
fi
for k in allow_extra_fields:false inject_prompt:true invalidate_downstream:true; do
    key=${k%%:*}; val=${k##*:}
    case $key in
        allow_extra_fields) fx="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$FORGE_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"; base_arm=sh04 ;;
        *) fx="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}" ;;
    esac
    SHAPES="${BASE_SHAPES/\"terminal\"/\"$key\": $val, \"terminal\"}" arm "shd_$key" "$fx"
    case $key in
        allow_extra_fields) ok=$([ "$RC" = 3 ] && grep -qx 'shapes.pipe.output' <<<"$(rules)" && echo y) ;;
        inject_prompt) ok=$(grep -q 'Reply with only a JSON object' <<<"$(req_text gen 1)" && echo y) ;;
        invalidate_downstream) ok=$([ "$(line STATUS)" = completed ] && [ "$(line STALE)" = "[]" ] && echo y) ;;
    esac
    if [ "$ok" = y ]; then pass "SH-D.$key" "$key: $val explicit behaves as absent"
    else fail "SH-D.$key" "$key: $val explicit differs from absent" "rc=$RC"; fi
done


# ---- SH-23 a stage's verdict is a validation of the agent stage it judges (A266, decision 33)
VAL_CDD='{"context_drift": {"enabled": true, "check_interval_turns": 1}, "behavioral_sequences": {"enabled": true}}'
# vshape STAGE VALIDATES_JSON [BASE]: the base shape with one stage's validates set.
vshape() {
    B="${3:-$BASE_SHAPES}" python3 -c '
import json, os, sys
s = json.loads(os.environ["B"])
s["pipe"]["stages"][sys.argv[1]]["validates"] = json.loads(sys.argv[2])
print(json.dumps(s))' "$1" "$2" | tr -d '\r'
}
vrecs() {  # VALIDATION_RECORDED rows: "config passed evidence keywords"
    [ -f "$D/tele.jsonl" ] || return 0
    python3 -c '
import json, sys
for l in sys.stdin.buffer:
    try: e = json.loads(l)
    except Exception: continue
    if e.get("event_type") == "VALIDATION_RECORDED":
        print(e.get("config_name"), e.get("passed"), e.get("evidence_count"), e.get("detail_keywords"))' < "$D/tele.jsonl" | tr -d '\r'
}
visit_validates() {  # the validates field of each PIPELINE_VISIT of STAGE
    python3 -c '
import json, sys
for l in sys.stdin.buffer:
    try: e = json.loads(l)
    except Exception: continue
    if e.get("event_type") == "PIPELINE_VISIT" and e.get("stage") == sys.argv[1]:
        print(e.get("validates", "-"))' "$1" < "$D/tele.jsonl" | tr -d '\r'
}
VAL_SHAPES=$(vshape validate '{"stage": "generate", "field": "passed"}')
RETRY_FX="{\"routes\": {\"ROLE-GEN\": {\"responses\": [$BAD_GEN, $GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"

EXTRA="$VAL_CDD" SHAPES="$BASE_SHAPES" arm sh23c "$RETRY_FX"
c_status=$(line STATUS); c_v=$(vrecs | grep -c . || true)
EXTRA="$VAL_CDD" SHAPES="$VAL_SHAPES" arm sh23 "$RETRY_FX"
v=$(vrecs); rows=$(cdd_rows)
if [ "$c_status" = completed ] && [ "$c_v" = 0 ]; then
    pass SH-23c "CONTROL: without validates the same run records no validation (A266 as found)"
else fail SH-23c "the control run" "status=$c_status validations=$c_v"; fi
if [ "$(line STATUS)" = completed ] && [ "$(line TRAIL)" = "generate,validate,generate,validate,publish" ] && \
   [ "$v" = "gen false -1 0
gen true -1 0" ] && [ "$(visit_validates validate | grep -c '"recorded":true')" = 2 ]; then
    pass SH-23 "each validate visit records its verdict on generate's handle: a fail, then a pass (VALIDATION_RECORDED)"
else
    fail SH-23 "the stage's verdict did not reach the agent it judges" "status=$(line STATUS) trail=$(line TRAIL) v=$(tr '\n' ';' <<<"$v") $(grep -m1 -i error <<<"$OUT")"
fi
# S22 (validation_outcome) charges the failure on gen's next analysed turn.
if grep -q "validation_outcome" <<<"$(sed -n 2p <<<"$rows")" && ! grep -q "validation_outcome" <<<"$(sed -n 1p <<<"$rows")"; then
    pass SH-23s "CDD's S22 fires on generate's turn after the failed validation, and not before it"
else
    fail SH-23s "S22 did not fire on the turn after the failure" "rows=$(tr '\n' ';' <<<"$rows")"
fi
# The trail re-derives with validates in its structure.
if [ -x "$NAAB_GOV" ]; then
    rp=$("$NAAB_GOV" replay "$D/tele.jsonl" --json 2>&1); rp_rc=$?
    if [ "$rp_rc" != 1 ] && ! grep -q '"DIVERGED"' <<<"$rp" && grep -q '"shape"' <<<"$rp"; then
        pass SH-23r "naab-gov replay reads a trail whose structure holds validates, and nothing diverges"
    else fail SH-23r "replay diverged on a validates trail" "rc=$rp_rc $(grep -m3 -i diverg <<<"$rp")"; fi
else unm SH-23r "naab-gov not built"; fi

# Detail and evidence pass through.
D_SHAPES=$(B="$BASE_SHAPES" python3 -c '
import json, os
s = json.loads(os.environ["B"])
p = s["pipe"]
p["fields"]["summary"] = {"type": "string"}
p["fields"]["count"] = {"type": "int"}
p["stages"]["validate"]["writes"] = ["passed", "errors", "summary", "count"]
p["stages"]["validate"]["validates"] = {"stage": "generate", "field": "passed", "detail": "summary", "evidence": "count"}
print(json.dumps(s))' | tr -d '\r')
RUN_TESTS_D='fn run_tests(r) {
    if (r["code"].contains("GOOD")) {
        return {"passed": true, "errors": [], "summary": "", "count": 4}
    }
    return {"passed": false, "errors": ["bad"], "summary": "parser rejects empty input tokens", "count": 3}
}'
EXTRA="$VAL_CDD" SHAPES="$D_SHAPES" arm sh23d "$RETRY_FX" "$RUN_TESTS_D
$DRIVER"
v=$(vrecs)
if [ "$(line STATUS)" = completed ] && [ "$(sed -n 1p <<<"$v" | awk '{print $1, $2, $3}')" = "gen false 3" ] && \
   [ "$(sed -n 1p <<<"$v" | awk '{print ($4 > 0)}')" = 1 ] && [ "$(sed -n 2p <<<"$v")" = "gen true 4 0" ]; then
    pass SH-23d "detail and evidence reach the validation (the failure's keywords, evidence 3 then 4)"
else
    fail SH-23d "detail or evidence did not reach the validation" "status=$(line STATUS) v=$(tr '\n' ';' <<<"$v") $(grep -m1 -i error <<<"$OUT")"
fi

# A stage judging one that has not run in this run records nothing.
N_SHAPES=$(vshape validate '{"stage": "publish", "field": "passed"}')
EXTRA="$VAL_CDD" SHAPES="$N_SHAPES" arm sh23n "{\"routes\": {\"ROLE-GEN\": {\"responses\": [$GOOD_GEN]}, \"ROLE-PUB\": {\"responses\": [$PUB_OK]}}}"
if [ "$(line STATUS)" = completed ] && [ -z "$(vrecs)" ] && \
   grep -q '"recorded":false' <<<"$(visit_validates validate)" && grep -q 'has not run in this run' <<<"$(visit_validates validate)"; then
    pass SH-23n "a verdict on a stage that has not run in this run is not recorded, and the visit says so"
else
    fail SH-23n "a verdict was recorded for a stage that had not run" "status=$(line STATUS) v=$(vrecs | tr '\n' ';') vis=$(visit_validates validate | tr '\n' ';')"
fi

# ---- SH-24 what the loader refuses in validates (each beside a twin that loads)
load_case sh24_twin "$VAL_SHAPES"; t1=$RC
load_case sh24_twin2 "$(vshape publish '{"stage": "generate", "field": "published"}')"; t2=$RC
if [ "$t1" = 0 ] && grep -q '^LOADED' <<<"$OUT" && [ "$t2" = 0 ]; then
    pass SH-24.0 "CONTROL: validate judging generate loads, and so does an agent stage judging another"
    n=0
    while IFS='|' read -r what stage val; do
        n=$((n+1))
        load_case "sh24_$n" "$(vshape "$stage" "$val")"
        if [ "$RC" = 4 ] && ! grep -q '^LOADED' <<<"$OUT" && grep -q 'validates' <<<"$OUT"; then
            pass "SH-24.$n" "refused at load: $what"
        else
            fail "SH-24.$n" "loaded: $what" "rc=$RC $(grep -m1 -i 'error\|validates' <<<"$OUT")"
        fi
    done <<'CASES'
a judged stage that is not an agent stage|publish|{"stage": "validate", "field": "published"}
a stage that judges itself|publish|{"stage": "publish", "field": "published"}
a field that is not a bool|validate|{"stage": "generate", "field": "errors"}
a field this stage does not write|validate|{"stage": "generate", "field": "published"}
a judged stage that does not exist|validate|{"stage": "nostage", "field": "passed"}
a detail that is not a string field|validate|{"stage": "generate", "field": "passed", "detail": "passed"}
an evidence that is not an int field|validate|{"stage": "generate", "field": "passed", "evidence": "code"}
an unknown key|validate|{"stage": "generate", "field": "passed", "weight": "x"}
no field|validate|{"stage": "generate"}
not an object|validate|"generate"
CASES
else
    fail SH-24.0 "the validates twins do not load; the refusals cannot be read" "rc=$t1/$t2 $(grep -m1 -i error <<<"$OUT")"
fi

finish
