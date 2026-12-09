#!/usr/bin/env bash
# test_shape_trail.sh -- a pipeline shape's trail, checked (Bundle 23 PR 3).
#
# agent.run_shape writes PIPELINE_RUN_START (now with the shape's fingerprint
# and structure), PIPELINE_INPUTS, one PIPELINE_VISIT per visit and
# PIPELINE_RUN_END. `naab-gov replay` re-derives each run from that trail
# alone, through the engine's own Record (include/naab/shape.h): visit order
# and numbers, caps, read and write versions, an immutable field written once,
# the cleared (or stale) lists, and the run's end. `naab-gov context
# shape:NAME` prints the declaration's fingerprint and structure, never clause
# text.
#
# Every trail here is written by a real naab-lang run; the edited copies are
# NEVER re-sealed (the project's rule: no forged-chain demo), so each also
# fails the chain check, and each arm asserts the shape check's own verdict
# and the detail it names. Each edit arm first checks the edit happened.
#
# Arms:
#   SR-00  control: three real runs (exhausted with a cleared field, completed,
#          stuck at the entry) replay MATCH, nothing diverged or unmeasured;
#          the run start carries a 64-hex fingerprint and the structure
#   SR-01  invalidate_downstream false: the `stale` lists replay MATCH
#   SR-02  routing a requires clause decides is UNMEASURABLE, never MATCH,
#          and nothing diverges
#   SR-03  the structure holds no clause text and no field type
#   SR-E1  a visit number edited                  -> DIVERGED (visit number)
#   SR-E2  a read's version edited                -> DIVERGED (reads)
#   SR-E3  a write's version edited               -> DIVERGED (write of)
#   SR-E4  a cleared list emptied                 -> DIVERGED (cleared list)
#   SR-E5  a visit deleted                        -> DIVERGED
#   SR-E6  completed edited to stuck              -> DIVERGED (terminal)
#   SR-E7  exhausted edited to stuck              -> DIVERGED (cap)
#   SR-E8  the end's visit count edited           -> DIVERGED (visits)
#   SR-E9  the structure removed                  -> UNMEASURABLE (no structure)
#   SR-E10 a cap lowered in the structure         -> DIVERGED (past the cap)
#   SR-E11 an owned field added to the inputs     -> DIVERGED (entry field)
#   SR-E12 a visit's stage edited                 -> DIVERGED
#   SR-E13 the last run's end deleted             -> UNMEASURABLE (no end)
#   SR-E14 a run's end deleted, another following -> DIVERGED (started while run)
#   SR-E15 an entry input added that routes to pub -> DIVERGED (came first, eligible)
#   SR-E16 stuck edited to exhausted              -> DIVERGED (no cap reached)
#   SR-E17 a rewritten field marked immutable     -> DIVERGED (immutable, second write)
#   SR-E18 a visit's writes emptied               -> DIVERGED (every field)
#   SR-E19 the first visit's stage edited         -> DIVERGED (not the entry)
#   SR-E20 a visit's actor edited                 -> DIVERGED (actor)
#   SR-E21 a stale list renamed cleared           -> DIVERGED (does not keep)
#   SR-E23 exhausted edited to completed          -> DIVERGED (not terminal)
#   SR-E24 SR-E1's edit beside an unreadable line -> UNMEASURABLE, not DIVERGED
#   SR-04  refused runs (in a visit; at the inputs, with no inputs event) and an
#          errored run (an fn actor threw) replay MATCH
#   SR-E22 a refused run's stopping stage edited  -> DIVERGED (could not follow)
#   SR-E25 a refusal edited in, in a capped stage -> DIVERGED (reached its cap)
#   SR-E26 a refusal edited in, its read unset    -> DIVERGED (read unset)
#   SR-E27 a stuck run's inputs deleted           -> DIVERGED (inputs not recorded)
#   SR-E29 a refusal edited in, behind an eligible -> DIVERGED (came first)
#   SR-E28 the fingerprint removed                -> DIVERGED (no fingerprint)
#   SR-05  two runs refused inside a run (an fn actor starts one; advisory)
#          replay MATCH beside it: each event carries its run's number
#   SR-05h the same at hard: the outer run ends "error", all MATCH
#   SR-E30 an inner run's number edited to the outer's -> DIVERGED (started twice)
#   SR-E31 inputs edited into the inner run       -> DIVERGED (started while run)
#   SR-E32 the inner run's end edited to stuck    -> DIVERGED (does not end refused)
#   SR-E33 a visit's run number removed           -> DIVERGED (outside a shape run)
#   SR-E34 a start's run number removed           -> DIVERGED (no run number)
#   SR-E35 every run number and structure removed -> UNMEASURABLE, never DIVERGED
#   SR-K   a trail with no shape run: the shape check counts nothing
#   CX-01  naab-gov context shape:NAME prints the fingerprint the run start
#          recorded, and the structure
#   CX-02  it prints no clause text and no field type (the no-value arm)
#   CX-03  an unknown shape is UNMEASURABLE (exit 2), not an empty report
#
# Kill table (2026-12-05; each mutant applied alone, the binaries rebuilt, this
# suite run -- and the ShapeTrail/ShapeProperty unit tests for shape.cpp, and
# test_rationale_sections.sh for the section table; all 49 killed: 39 in the
# first round, the run-number mutants N1-N8, E1, E2 in the second):
#   gov_replay.cpp, the shape check:
#   R1   visit number not compared                  -> SR-E1 SR-E24
#   R2   reads not compared                         -> SR-E2
#   R3   write version not compared                 -> SR-E3
#   R4   cleared/stale list not compared            -> SR-E4
#   R5   a visit not in `next` accepted             -> SR-E5 SR-E12
#   R6   an eligible candidate ahead not refused    -> SR-E15
#   R7   past the cap accepted                      -> SR-E10
#   R8   an owned field accepted as an input        -> SR-E11
#   R9   completed with a non-terminal last visit   -> SR-E23
#   R9b  stuck/exhausted after a terminal visit     -> SR-E6
#   R10  stuck while a candidate was capped         -> SR-E7
#   R11  the end's visit count not compared         -> SR-E8
#   R12  a start with no structure reads MATCH      -> SR-E9
#   R13  a run with no end not reported             -> SR-E13
#   R14  (the first round's "a start inside an open run accepted"; that note
#        is gone with run numbers -- N8 is its successor)
#   R15  exhausted with no candidate capped         -> SR-E16
#   R16  an immutable field's second write accepted -> SR-E17
#   R17  a visit writing fewer fields accepted      -> SR-E18
#   R18  the first visit need not be the entry      -> SR-E19
#   R19  the actor not compared                     -> SR-E20
#   R20  the other list's key accepted              -> SR-E21
#   R21  a refusal's stopping stage not compared    -> SR-E22
#   R22a a clause-decided visit reads MATCH         -> SR-02
#   R22b a clause-decided end reads MATCH           -> SR-02
#   R23  the inputs decision not counted            -> SR-00 SR-01 SR-04
#   R24  DIVERGED beside an unreadable line         -> SR-E24
#   R25  "shape" not among the checks reported      -> every arm but SR-03, the CX arms
#   T1   a finished run without inputs accepted     -> SR-E27
#   T2   a refusal in a stage whose read was unset  -> SR-E26
#   T3   a refusal in a capped stage                -> SR-E25
#   T4   a structure with no fingerprint accepted   -> SR-E28
#   T5   a refusal behind an eligible candidate     -> SR-E29
#   N1   the run number ignored (one key)           -> SR-05 SR-05h, SR-00.. (no run number)
#   N2   inputs of a run started inside another     -> SR-E31
#   N3   such a run's end not required refused/0    -> SR-E32
#   N4   a structure with no run number accepted    -> SR-E34
#   N5   an orphan event of numbered runs UNMEAS.   -> SR-E33
#   N6   unnumbered overlapping runs DIVERGED       -> SR-E35
#   N7   a run number started twice not reported    -> SR-E30
#   N8   a run started inside another not marked    -> SR-E14 SR-E31 SR-E32
#   E1   agent_impl.cpp: one run number for every call -> SR-05 SR-05h SR-E14 SR-E30..32
#   E2   agent_impl.cpp: PIPELINE_VISIT without it  -> SR-00.. (every visit an orphan)
#   gov_context.cpp, shape.cpp, governance_engine.cpp, agent_impl.cpp:
#   C1   context prints the ensures clauses         -> CX-02
#   C2   context's fingerprint not the run's        -> CX-01
#   C3   the fingerprint leaves out the clauses     -> unit ShapeTrail.FingerprintCoversTheWholeDeclaration
#   C4   the structure holds the ensures text       -> SR-00..SR-E24, CX-02, three ShapeTrail unit tests
#   C5   parseStructure takes owner != writer       -> unit ShapeTrail.ParseStructureRefusesWhatNoShapeIs
#   C6   separation reads the shapes section (A263) -> test_rationale_sections.sh RS-R
#   C7   the run start records no structure         -> every SR arm but SR-E9, SR-E13, SR-E14, SR-K

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="$ROOT/build/naab-lang"
GOV="$ROOT/build/naab-gov"
source "$ROOT/tests/helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
echo "=== test_shape_trail.sh ==="
for b in "$NAAB" "$GOV"; do
    if [ ! -x "$b" ]; then echo "  UNMEASURABLE: $(basename "$b") not built"; exit 1; fi
done

W="$(mktemp -d "${TMPDIR:-/tmp}/naab_shape_trail.XXXXXX")"
trap 'if [ -n "${TRAIL_KEEP:-}" ]; then echo "kept: $W"; else rm -rf "$W"; fi' EXIT

# A config with telemetry chained, and the shapes given in $1 (JSON text).
mkconf() {
    SHAPES="$1" python3 - <<'PY' > govern.json
import json, os, sys
cfg = {"mode": "enforce", "security": {"sandbox_level": "elevated"},
       "telemetry": {"enabled": True, "output_file": "tel.jsonl",
                     "tamper_evidence": {"enabled": True}},
       "shapes": json.loads(os.environ["SHAPES"])}
sys.stdout.write(json.dumps(cfg, indent=1))
PY
}

# "Spin": gen is capped at 2 and does not read verdict, so its second visit
# clears the verdict derived from the first code. pub reads gate, an entry
# field supplied only by run B, so without it the run is exhausted -- every
# routing decision here is decided by a read or a cap, which the trail records.
# "Idle": its entry reads an entry field run C does not supply -> stuck.
SPIN='"Spin": {
   "entry": "gen", "terminal": ["pub"], "invalidate_downstream": INVALIDATE,
   "fields": {"req": {"type": "string", "required_at_entry": true, "immutable": true},
              "gate": {"type": "bool"},
              "code": {"type": "string"},
              "verdict": {"type": "string"},
              "out": {"type": "string"}},
   "stages": {
     "gen":   {"actor": "fn:gen", "reads": ["req"], "writes": ["code"], "next": ["check"], "max_visits": 2},
     "check": {"actor": "fn:check", "reads": ["code"], "writes": ["verdict"], "next": ["pub", "gen"],
               "ensures": ["len(verdict) > 0"]},
     "pub":   {"actor": "fn:pub", "reads": ["verdict", "gate"], "writes": ["out"]}}}'
IDLE='"Idle": {
   "entry": "go", "terminal": ["go"],
   "fields": {"seed": {"type": "string"}, "done": {"type": "bool"}},
   "stages": {"go": {"actor": "fn:go", "reads": ["seed"], "writes": ["done"]}}}'
# "Gated": pub is chosen by a requires clause; the trail does not record it.
GATED='"Gated": {
   "entry": "gen", "terminal": ["pub"],
   "fields": {"req": {"type": "string", "required_at_entry": true},
              "code": {"type": "string"}, "ok": {"type": "bool"}, "out": {"type": "string"}},
   "stages": {
     "gen":   {"actor": "fn:gen", "reads": ["req"], "writes": ["code"], "next": ["check"], "max_visits": 2},
     "check": {"actor": "fn:gcheck", "reads": ["code"], "writes": ["ok"], "next": ["pub", "gen"]},
     "pub":   {"actor": "fn:pub", "reads": ["ok"], "writes": ["out"], "requires": ["ok == true"]}}}'

PROGRAM='use agent
fn gen(r) { return {"code": "c-" + r["req"]} }
fn check(r) { return {"verdict": "seen " + r["code"]} }
fn gcheck(r) { return {"ok": false} }
fn pub(r) { return {"out": "done"} }
fn go(r) { return {"done": true} }
main {
    let a = agent.run_shape("Spin", {"req": "x"})
    print("A=" + a["status"])
    let b = agent.run_shape("Spin", {"req": "y", "gate": true})
    print("B=" + b["status"])
    let c = agent.run_shape("Idle", {})
    print("C=" + c["status"])
}'

# run_case DIR SHAPES PROGRAM: a real run in DIR; sets OUT RC.
run_case() {
    mkdir -p "$1"; ( cd "$1" && mkconf "$2" && printf '%s\n' "$3" > t.naab )
    RC=0; OUT="$(cd "$1" && timeout 60s "$NAAB" run t.naab 2>&1 | tr -d '\r')" || RC=$?
}

# replay FILE -> sets RJ (the --json report) and RRC (exit status)
replay() {
    RJ="$(cd "$(dirname "$1")" && "$GOV" replay "$(basename "$1")" --json 2>/dev/null | tr -d '\r')"; RRC=$?
}
# count CHECK VERDICT (match|diverged|unmeasurable) from $RJ
count() { python3 -c "import json,sys; print(json.load(sys.stdin.buffer)['checks'][sys.argv[1]][sys.argv[2]])" "$1" "$2" <<<"$RJ" 2>/dev/null || echo "?"; }
# details CHECK: the shape findings' details, one per line
details() { python3 -c "
import json,sys
for f in json.load(sys.stdin.buffer)['findings']:
    if f['check']==sys.argv[1]: print(f['verdict'], f['detail'])" "$1" <<<"$RJ" 2>/dev/null; }

# ---- the real runs ----------------------------------------------------------
D0="$W/r0"
run_case "$D0" "{${SPIN/INVALIDATE/true}, $IDLE}" "$PROGRAM"
if ! grep -q '^A=exhausted' <<<"$OUT" || ! grep -q '^B=completed' <<<"$OUT" || ! grep -q '^C=stuck' <<<"$OUT" \
   || [ ! -s "$D0/tel.jsonl" ]; then
    unm "SR-00" "the fixture runs did not end exhausted/completed/stuck (rc=$RC) -- every arm below is unmeasurable"
    printf '%s\n' "$OUT" | head -8 | sed 's/^/      /'
    echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
fi
T0="$D0/tel.jsonl"

# ---- SR-00 control ----------------------------------------------------------
replay "$T0"
M="$(count shape match)"; DV="$(count shape diverged)"; UN="$(count shape unmeasurable)"
# inputs + 4 visits + end (A), inputs + 3 visits + end (B), inputs + end (C)
if [ "$RRC" = 0 ] && [ "$M" = 13 ] && [ "$DV" = 0 ] && [ "$UN" = 0 ] && [ "$(count chain match)" -ge 1 ]; then
    pass "SR-00" "three real runs replay MATCH (13 shape decisions), nothing diverged or unmeasured"
else
    fail "SR-00" "rc=$RRC match=$M diverged=$DV unmeasurable=$UN" "$(details shape | head -3)"
fi
CLEARED="$(python3 -c "
import json,sys
n=0
for l in sys.stdin.buffer:
    e=json.loads(l)
    if e.get('event_type')=='PIPELINE_VISIT' and json.loads(e.get('cleared','[]')): n+=1
print(n)" < "$T0" 2>/dev/null)"
FP="$(python3 -c "
import json,sys
for l in sys.stdin.buffer:
    e=json.loads(l)
    if e.get('event_type')=='PIPELINE_RUN_START' and e.get('shape')=='Spin':
        print(e.get('fingerprint','')); break" < "$T0" 2>/dev/null)"
if [ "$CLEARED" -ge 1 ] && [[ "$FP" =~ ^[0-9a-f]{64}$ ]]; then
    pass "SR-00b" "a visit cleared a field ($CLEARED), and the run start carries a fingerprint"
else
    fail "SR-00b" "cleared=$CLEARED fingerprint=$FP"
fi

# ---- SR-01 invalidate_downstream false --------------------------------------
D1="$W/r1"
run_case "$D1" "{${SPIN/INVALIDATE/false}, $IDLE}" "$PROGRAM"
replay "$D1/tel.jsonl"
STALE_N="$(grep -c '"stale":"\[{' "$D1/tel.jsonl" 2>/dev/null || true)"
if [ "$RRC" = 0 ] && [ "$(count shape match)" = 13 ] && [ "$(count shape diverged)" = 0 ] && [ "${STALE_N:-0}" -ge 1 ]; then
    pass "SR-01" "stale lists ($STALE_N) replay MATCH"
else
    fail "SR-01" "rc=$RRC match=$(count shape match) stale_events=$STALE_N" "$(details shape | head -2)"
fi

# ---- SR-02 a requires clause decides ----------------------------------------
D2="$W/r2"
run_case "$D2" "{$GATED}" "$(printf '%s\n' "$PROGRAM" | sed 's/"Spin", {"req": "x"}/"Gated", {"req": "x"}/; /let b = /d; /print("B=/d; /let c = /d; /print("C=/d')"
replay "$D2/tel.jsonl"
# Two decisions: the visit after check (pub came first with its reads set) and
# the end (pub's clause decides exhausted against stuck).
if grep -q '^A=exhausted' <<<"$OUT" && [ "$(count shape unmeasurable)" = 2 ] && [ "$(count shape diverged)" = 0 ] \
   && [ "$RRC" = 2 ] && grep -q 'requires clause' <<<"$(details shape)"; then
    pass "SR-02" "routing decided by a requires clause reads UNMEASURABLE ($(count shape unmeasurable)), nothing diverged"
else
    fail "SR-02" "out=$(head -1 <<<"$OUT") rc=$RRC unm=$(count shape unmeasurable) div=$(count shape diverged)"
fi

# ---- SR-03 the structure holds no clause text, no type ----------------------
STRUCT="$(python3 -c "
import json,sys
for l in sys.stdin.buffer:
    e=json.loads(l)
    if e.get('event_type')=='PIPELINE_RUN_START' and e.get('shape')=='Spin':
        print(e.get('structure','')); break" < "$T0" 2>/dev/null)"
if grep -q '"max_visits":2' <<<"$STRUCT" && grep -q '"ensures":1' <<<"$STRUCT" \
   && ! grep -q 'len(verdict)' "$T0" && ! grep -q '"type"' <<<"$STRUCT"; then
    pass "SR-03" "the structure counts clauses and holds no clause text or field type"
else
    fail "SR-03" "structure: ${STRUCT:0:160}"
fi

# ---- edited copies (never re-sealed) ----------------------------------------
# edit NAME PYTHON: copy T0 to $W/NAME.jsonl through a python edit of the
# events; the edit is a function body over `ev` (a list of event dicts,
# file order) and must change something or the arm is unmeasurable.
EDIT_PY='
import json, sys
import copy
lines = [l for l in sys.stdin.buffer.read().split(b"\n") if l.strip()]
ev = [json.loads(l) for l in lines]
# An event the edit leaves alone is written back byte for byte.
orig = {id(e): (l, copy.deepcopy(e)) for l, e in zip(lines, ev)}
def nth(t, k=0, **match):
    seen = 0
    for i, e in enumerate(ev):
        if e.get("event_type") == t and all(e.get(a) == b for a, b in match.items()):
            if seen == k: return i
            seen += 1
    raise SystemExit("no such event")
def setj(i, key, fn):
    v = json.loads(ev[i][key]); v = fn(v); ev[i][key] = json.dumps(v, separators=(",", ":"))
exec(sys.argv[1])
def out(e):
    o = orig.get(id(e))
    if o is not None and o[1] == e: return o[0] + b"\n"
    return json.dumps(e, separators=(",", ":"), ensure_ascii=False).encode() + b"\n"
sys.stdout.buffer.write(b"".join(out(e) for e in ev))
'
edit() {
    local out="$W/$1.jsonl"
    local src="${3:-$T0}"
    if ! python3 -c "$EDIT_PY" "$2" < "$src" > "$out" 2>"$W/$1.err"; then EDITED=0; return; fi
    if cmp -s "$out" "$src"; then EDITED=0; else EDITED=1; fi
    replay "$out"
}
# expect ARM VERDICT PHRASE DESCRIPTION
expect() {
    if [ "$EDITED" != 1 ]; then unm "$1" "the edit changed nothing ($(head -1 "$W/$1.err" 2>/dev/null))"; return; fi
    local col; col="$(tr 'A-Z' 'a-z' <<<"$2")"
    local d; d="$(details shape | grep "^$2")"
    if [ "$(count shape "$col")" -ge 1 ] && grep -qF -- "$3" <<<"$d"; then
        pass "$1" "$4"
    else
        fail "$1" "$4" "shape: m=$(count shape match) d=$(count shape diverged) u=$(count shape unmeasurable); $(details shape | head -2 | tr '\n' '|')"
    fi
}

edit SR-E1 'i = nth("PIPELINE_VISIT", 1, stage="gen"); ev[i]["visit"] = "3"'
expect SR-E1 DIVERGED "visit number" "a visit number edited"
edit SR-E2 'i = nth("PIPELINE_VISIT", 1, stage="check"); setj(i, "reads", lambda r: {k: v + 1 for k, v in r.items()})'
expect SR-E2 DIVERGED "recorded reads" "a read version edited"
edit SR-E3 'i = nth("PIPELINE_VISIT", 0, stage="check"); setj(i, "writes", lambda w: {k: dict(v, version=v["version"] + 1) for k, v in w.items()})'
expect SR-E3 DIVERGED "write of" "a write version edited"
edit SR-E4 '
i = next(i for i, e in enumerate(ev) if e.get("event_type") == "PIPELINE_VISIT" and json.loads(e.get("cleared", "[]")))
ev[i]["cleared"] = "[]"'
expect SR-E4 DIVERGED "list is not what the record" "a cleared list emptied"
edit SR-E5 'del ev[nth("PIPELINE_VISIT", 0, stage="check")]'
expect SR-E5 DIVERGED "is not in the \`next\` of gen" "a visit deleted"
edit SR-E6 'i = nth("PIPELINE_RUN_END", 1, shape="Spin"); ev[i]["status"] = "stuck"'
expect SR-E6 DIVERGED "terminal stage" "completed edited to stuck"
edit SR-E7 'i = nth("PIPELINE_RUN_END", 0, shape="Spin"); ev[i]["status"] = "stuck"'
expect SR-E7 DIVERGED "only by its cap" "exhausted edited to stuck"
edit SR-E8 'i = nth("PIPELINE_RUN_END", 1, shape="Spin"); ev[i]["visits"] = "5"'
expect SR-E8 DIVERGED "the trail records" "the end's visit count edited"
edit SR-E9 'i = nth("PIPELINE_RUN_START", 0, shape="Spin"); del ev[i]["structure"]'
expect SR-E9 UNMEASURABLE "records no structure" "the structure removed"
edit SR-E10 '
i = nth("PIPELINE_RUN_START", 0, shape="Spin")
setj(i, "structure", lambda s: dict(s, stages=[dict(st, max_visits=1) if st["name"] == "gen" else st for st in s["stages"]]))'
expect SR-E10 DIVERGED "past the stage" "a cap lowered in the structure"
edit SR-E11 'i = nth("PIPELINE_INPUTS", 0, shape="Spin"); setj(i, "inputs", lambda d: dict(d, code="0" * 64))'
expect SR-E11 DIVERGED "not an entry field" "an owned field added to the inputs"
edit SR-E12 'i = nth("PIPELINE_VISIT", 0, stage="check"); ev[i]["stage"] = "pub"; ev[i]["actor"] = "fn:pub"'
expect SR-E12 DIVERGED "visit of pub: it is not in the \`next\`" "a visit's stage edited"
edit SR-E13 'del ev[nth("PIPELINE_RUN_END", 0, shape="Idle")]'
expect SR-E13 UNMEASURABLE "recorded no end" "the last run's end deleted"
edit SR-E14 'del ev[nth("PIPELINE_RUN_END", 1, shape="Spin")]'
expect SR-E14 DIVERGED "started while run" "a run's end deleted, another run following"

edit SR-E15 'i = nth("PIPELINE_INPUTS", 0, shape="Spin"); setj(i, "inputs", lambda d: dict(d, gate="0" * 64))'
expect SR-E15 DIVERGED "comes first in \`next\` and was eligible" "an entry input added that would have routed the run to pub"
edit SR-E16 'i = nth("PIPELINE_RUN_END", 0, shape="Idle"); ev[i]["status"] = "exhausted"'
expect SR-E16 DIVERGED "no candidate had reached its cap" "stuck edited to exhausted"
edit SR-E17 '
i = nth("PIPELINE_RUN_START", 0, shape="Spin")
setj(i, "structure", lambda s: dict(s, fields=[dict(f, immutable=True) if f["name"] == "code" else f for f in s["fields"]]))'
expect SR-E17 DIVERGED "immutable field code a second time" "a field the cycle rewrites marked immutable in the structure"
edit SR-E18 'i = nth("PIPELINE_VISIT", 0, stage="check"); ev[i]["writes"] = "{}"'
expect SR-E18 DIVERGED "did not record every field" "a visit's writes emptied"
edit SR-E19 'i = nth("PIPELINE_VISIT", 0, stage="gen"); ev[i]["stage"] = "check"; ev[i]["actor"] = "fn:check"'
expect SR-E19 DIVERGED "first visit is not the entry" "the first visit's stage edited"
edit SR-E20 'i = nth("PIPELINE_VISIT", 0, stage="check"); ev[i]["actor"] = "fn:pub"'
expect SR-E20 DIVERGED "actor recorded is not the stage" "a visit's actor edited"
edit SR-E21 '
i = next(i for i, e in enumerate(ev) if e.get("event_type") == "PIPELINE_VISIT" and e.get("stale", "[]") != "[]")
ev[i]["cleared"] = ev[i].pop("stale")' "$D1/tel.jsonl"
expect SR-E21 DIVERGED "which this shape does not keep" "a stale list renamed cleared (invalidate_downstream false)"

edit SR-E23 'i = nth("PIPELINE_RUN_END", 0, shape="Spin"); ev[i]["status"] = "completed"'
expect SR-E23 DIVERGED "last visit is not a terminal stage" "exhausted edited to completed"
# A line the chain pass cannot read may be the missing event, so the same
# edit as SR-E1 beside an unreadable line is UNMEASURABLE, never DIVERGED.
edit SR-E24 'i = nth("PIPELINE_VISIT", 1, stage="gen"); ev[i]["visit"] = "3"'
if [ "$EDITED" = 1 ]; then printf 'not json\n' >> "$W/SR-E24.jsonl"; replay "$W/SR-E24.jsonl"; fi
if [ "$EDITED" = 1 ] && [ "$(count shape diverged)" = 0 ] && grep -qF "visit number" <<<"$(details shape | grep '^UNMEASURABLE')"; then
    pass "SR-E24" "beside an unreadable line, an edit reads UNMEASURABLE, not DIVERGED"
else
    fail "SR-E24" "an edit beside an unreadable line" "d=$(count shape diverged) u=$(count shape unmeasurable)"
fi

# ---- SR-04 a run refused, a run an fn actor's throw ended -------------------
D4="$W/r4"
BAD_SHAPES='"level": "advisory",
   "Bad": {"entry": "gen", "terminal": ["check"],
     "fields": {"req": {"type": "string", "required_at_entry": true}, "code": {"type": "string"}, "verdict": {"type": "string"}},
     "stages": {"gen": {"actor": "fn:gen", "reads": ["req"], "writes": ["code"], "next": ["check"]},
                "check": {"actor": "fn:badcheck", "reads": ["code"], "writes": ["verdict"]}}},
   "Boom": {"entry": "gen", "terminal": ["check"],
     "fields": {"req": {"type": "string", "required_at_entry": true}, "code": {"type": "string"}, "verdict": {"type": "string"}},
     "stages": {"gen": {"actor": "fn:gen", "reads": ["req"], "writes": ["code"], "next": ["check"]},
                "check": {"actor": "fn:boom", "reads": ["code"], "writes": ["verdict"]}}}'
BAD_PROGRAM='use agent
fn gen(r) { return {"code": "c-" + r["req"]} }
fn badcheck(r) { return {"verdict": 5} }
fn boom(r) { throw "boom" }
main {
    let a = agent.run_shape("Bad", {"req": "x"})
    print("A=" + a["status"])
    try {
        let b = agent.run_shape("Boom", {"req": "y"})
        print("B=" + b["status"])
    } catch (e) {
        print("B=threw")
    }
    let c = agent.run_shape("Bad", {})
    print("C=" + c["status"])
}'
run_case "$D4" "{$BAD_SHAPES}" "$BAD_PROGRAM"
replay "$D4/tel.jsonl"
ENDS="$(grep -o '"status":"[a-z]*"' "$D4/tel.jsonl" | sort | tr '\n' ' ')"
# Bad: inputs, gen, end (check stopped); Boom: the same; Bad again: refused at
# its inputs, so its end alone.
if grep -q '^A=refused' <<<"$OUT" && grep -q '^B=threw' <<<"$OUT" && grep -q '^C=refused' <<<"$OUT" \
   && grep -q '"status":"error"' <<<"$ENDS" \
   && [ "$RRC" = 0 ] && [ "$(count shape match)" = 7 ] && [ "$(count shape diverged)" = 0 ]; then
    pass "SR-04" "refused runs (in a visit, at the inputs) and an fn actor's throw replay MATCH (the stopped visit is counted, not recorded)"
else
    fail "SR-04" "out=$(tr '\n' ' ' <<<"$OUT" | head -c 120) ends=$ENDS rc=$RRC m=$(count shape match)"
fi
edit SR-E22 'i = nth("PIPELINE_RUN_END", 0, shape="Bad"); ev[i]["last_stage"] = "gen"' "$D4/tel.jsonl"
expect SR-E22 DIVERGED "could not follow gen" "a refused run's stopping stage edited"
edit SR-E25 'i = nth("PIPELINE_RUN_END", 0, shape="Spin"); ev[i].update(status="refused", visits="5", last_stage="gen")'
expect SR-E25 DIVERGED "which had reached its cap" "an exhausted end edited to a refusal in a capped stage"
edit SR-E26 'i = nth("PIPELINE_RUN_END", 0, shape="Spin"); ev[i].update(status="refused", visits="5", last_stage="pub")'
expect SR-E26 DIVERGED "whose read gate was unset" "an exhausted end edited to a refusal in a stage whose read was unset"
edit SR-E27 'del ev[nth("PIPELINE_INPUTS", 0, shape="Idle")]'
expect SR-E27 DIVERGED "inputs are not recorded" "a stuck run's inputs deleted"
edit SR-E29 '
del ev[nth("PIPELINE_VISIT", 0, stage="pub")]
i = nth("PIPELINE_RUN_END", 1, shape="Spin"); ev[i].update(status="refused", visits="3", last_stage="gen")'
expect SR-E29 DIVERGED "pub comes first in \`next\` and was eligible" "a refusal edited in, in a stage another eligible one came before"
edit SR-E28 'i = nth("PIPELINE_RUN_START", 0, shape="Spin"); del ev[i]["fingerprint"]'
expect SR-E28 DIVERGED "no fingerprint" "the fingerprint removed beside the structure"

# ---- SR-05 a run refused inside another -------------------------------------
# check (an fn: actor) starts another shape run, which the engine refuses: that
# run's start and end are written among the outer run's events. Each event
# carries its run's number (`shape_run`), and replay keys runs by it.
NEST_PROGRAM='use agent
fn gen(r) { return {"code": "c-" + r["req"]} }
fn check(r) {
    let inner = agent.run_shape("Idle", {})
    print("INNER=" + inner["status"])
    return {"verdict": "seen " + r["code"]}
}
fn pub(r) { return {"out": "done"} }
fn go(r) { return {"done": true} }
main {
    let a = agent.run_shape("Spin", {"req": "x"})
    print("A=" + a["status"])
}'
D5="$W/r5"
run_case "$D5" "{\"level\": \"advisory\", ${SPIN/INVALIDATE/true}, $IDLE}" "$NEST_PROGRAM"
T5="$D5/tel.jsonl"
replay "$T5"
STARTS5="$(grep -c '"event_type":"PIPELINE_RUN_START"' "$T5" 2>/dev/null || true)"
NUMS5="$(grep -o '"shape_run":"[0-9]*"' "$T5" 2>/dev/null | sort -u | wc -l)"
# outer: inputs + 4 visits + end; each of the two inner runs: its end
if grep -q '^A=exhausted' <<<"$OUT" && [ "$(grep -c '^INNER=refused' <<<"$OUT")" = 2 ] && [ "$STARTS5" = 3 ] \
   && [ "$NUMS5" = 3 ] && [ "$RRC" = 0 ] && [ "$(count shape match)" = 8 ] && [ "$(count shape diverged)" = 0 ] \
   && [ "$(count shape unmeasurable)" = 0 ]; then
    pass "SR-05" "two runs refused inside a run (advisory) replay MATCH beside it (8 decisions, 3 run numbers)"
else
    fail "SR-05" "out=$(tr '\n' ' ' <<<"$OUT" | head -c 100) starts=$STARTS5 numbers=$NUMS5 rc=$RRC m=$(count shape match) d=$(count shape diverged) u=$(count shape unmeasurable)" "$(details shape | head -2 | tr '\n' '|')"
fi
D5H="$W/r5h"
run_case "$D5H" "{${SPIN/INVALIDATE/true}, $IDLE}" "$NEST_PROGRAM"
replay "$D5H/tel.jsonl"
# hard: the inner refusal ends the program; the outer run closes as "error"
# in the visit it stopped (counted, not recorded): inputs + gen + end, inner end
if [ "$RC" = 3 ] && ! grep -q '^A=' <<<"$OUT" && grep -q '"status":"error"' "$D5H/tel.jsonl" \
   && [ "$(count shape match)" = 4 ] && [ "$(count shape diverged)" = 0 ] && [ "$(count shape unmeasurable)" = 0 ]; then
    pass "SR-05h" "a run refused inside a run (hard) and the run it ended replay MATCH (4 decisions)"
else
    fail "SR-05h" "rc=$RC m=$(count shape match) d=$(count shape diverged) u=$(count shape unmeasurable)" "$(details shape | head -2 | tr '\n' '|')"
fi
edit SR-E30 'i = nth("PIPELINE_RUN_START", 0, shape="Idle"); ev[i]["shape_run"] = ev[nth("PIPELINE_RUN_START", 0, shape="Spin")]["shape_run"]' "$T5"
expect SR-E30 DIVERGED "started twice" "an inner run's number edited to the outer run's"
edit SR-E31 '
i = nth("PIPELINE_RUN_START", 0, shape="Idle"); j = nth("PIPELINE_INPUTS", 0, shape="Spin")
x = dict(ev[j]); x.update(shape="Idle", shape_run=ev[i]["shape_run"], inputs="{}"); ev.insert(i + 1, x)' "$T5"
expect SR-E31 DIVERGED "its inputs are recorded, but it started while run" "inputs edited into a run started inside another"
edit SR-E32 'i = nth("PIPELINE_RUN_END", 0, shape="Idle"); ev[i]["status"] = "stuck"' "$T5"
expect SR-E32 DIVERGED "does not end refused" "a run started inside another edited to end stuck"
edit SR-E33 'i = nth("PIPELINE_VISIT", 1, shape="Spin"); del ev[i]["shape_run"]' "$T5"
expect SR-E33 DIVERGED "a visit recorded outside a shape run" "a visit's run number removed"
edit SR-E34 'i = nth("PIPELINE_RUN_START", 0, shape="Spin"); del ev[i]["shape_run"]' "$T5"
expect SR-E34 DIVERGED "no run number" "the run number removed from a start that records a structure"
# A writer that numbers no runs (and records no structure) cannot tell a run
# refused inside another from its host: UNMEASURABLE, never DIVERGED.
edit SR-E35 '
for e in ev:
    if str(e.get("event_type", "")).startswith("PIPELINE_"):
        for k in ("shape_run", "structure", "fingerprint"): e.pop(k, None)' "$T5"
if [ "$EDITED" = 1 ] && [ "$(count shape diverged)" = 0 ] && grep -qF "numbers no runs" <<<"$(details shape | grep '^UNMEASURABLE')"; then
    pass "SR-E35" "a trail of unnumbered runs with a run inside another reads UNMEASURABLE, not DIVERGED"
else
    fail "SR-E35" "unnumbered nested runs" "d=$(count shape diverged) u=$(count shape unmeasurable); $(details shape | head -2 | tr '\n' '|')"
fi

# ---- SR-K no shape run ------------------------------------------------------
DK="$W/rk"; mkdir -p "$DK"
( cd "$DK" && mkconf '{}' && printf 'main {\n    print("K")\n}\n' > t.naab && "$NAAB" run t.naab >/dev/null 2>&1 )
replay "$DK/tel.jsonl"
if [ -s "$DK/tel.jsonl" ] && [ "$(count shape match)" = 0 ] && [ "$(count shape diverged)" = 0 ] \
   && [ "$(count shape unmeasurable)" = 0 ] && [ "$(count chain match)" -ge 1 ]; then
    pass "SR-K" "a trail with no shape run: the shape check counts nothing, the chain still matches"
else
    fail "SR-K" "shape m=$(count shape match) d=$(count shape diverged) u=$(count shape unmeasurable)"
fi

# ---- naab-gov context shape:NAME --------------------------------------------
CX="$(cd "$D0" && "$GOV" context shape:Spin --json 2>&1 | tr -d '\r')"; CRC=$?
CFP="$(python3 -c "import json,sys; print(json.load(sys.stdin.buffer)['shape']['fingerprint'])" <<<"$CX" 2>/dev/null)"
if [ "$CRC" = 0 ] && [ -n "$CFP" ] && [ "$CFP" = "$FP" ] && grep -q '"max_visits": 2' <<<"$CX"; then
    pass "CX-01" "context prints the fingerprint the run recorded, and the structure"
else
    fail "CX-01" "rc=$CRC context=${CFP:-none} run=${FP:-none}"
fi
CXT="$(cd "$D0" && "$GOV" context shape:Spin 2>&1 | tr -d '\r')"
if ! grep -q 'len(verdict)' <<<"$CX$CXT" && ! grep -q '"type"' <<<"$CX" && grep -q 'ensures' <<<"$CXT" \
   && grep -qi 'fingerprint' <<<"$CXT"; then
    pass "CX-02" "context shows the clause counts, never a clause's text or a field's type"
else
    fail "CX-02" "$(grep -n 'len(verdict)\|"type"' <<<"$CX$CXT" | head -2)"
fi
CXU="$(cd "$D0" && "$GOV" context shape:Nope 2>&1 | tr -d '\r')"; CURC=$?
if [ "$CURC" = 2 ] && grep -q 'UNMEASURABLE' <<<"$CXU"; then
    pass "CX-03" "an unknown shape is UNMEASURABLE (exit 2)"
else
    fail "CX-03" "rc=$CURC $(head -1 <<<"$CXU")"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ] && [ "$UNM" = 0 ]
