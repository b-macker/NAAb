#!/usr/bin/env bash
# ============================================================
# test_attestation_own_record.sh -- a refusal attestation carries its own
# refusal's record (A204, Bundle 22 PR 1)
#
# enforce() pushes the refusal's CheckResult, releases the results lock, and
# then writes the RefusalAttestation. The attestation took its rationale,
# decision trace, escalation flag and CWE ids from check_results_.back(),
# which under concurrent recording (VM async fns, agent.batch) is often
# another thread's result -- the shape A65 fixed in the escalation branch. It
# now finds its own record by id.
#
# Two rules refuse at DETECT (catchable, so a run makes hundreds) from
# concurrent async fns, each section with its own rationale.
#
#   AT-00  CONTROL: the program finishes and both rules are attested
#   AT-00s CONTROL: one refusal, no concurrency, carries its rationale
#   AT-01  every attestation's rationale is its own rule's, none empty
#
# Measured on master (62ed81e8, observed, this suite's AT-01 run): 152 of 400
# attestations carried the other rule's rationale and 61 none. The fixed
# build: 0 and 0.
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   M-A1  the attestation reads check_results_.back() again   -> AT-01 red
#   M-A2  the DETECT path passes record id 0 (none found)    -> AT-00s red (the suite stops there)
# On master AT-01 is red; the controls pass there.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_attest_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { local d="${3:-}"; d="${d//$'\r'/\\r}"; FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${d:+ -- $d}"; }

echo "=== test_attestation_own_record.sh ==="
[ -x "$NAAB" ] || { echo "  UNMEASURABLE: naab-lang not built"; exit 1; }

cfg() {
    mkdir -p "$1"
    cat > "$1/govern.json" <<'EOF'
{"version": "4.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true}},
 "audit": {"level": "basic", "output_file": "audit.jsonl", "provenance": {"enabled": true, "record_attestations": true}},
 "taint_tracking": {"enabled": true, "level": "detect", "rationale": "RATIONALE_TAINT", "sources": ["env.get"], "sinks": ["file.write"]},
 "codegen": {"enabled": true, "level": "detect", "rationale": "RATIONALE_CODEGEN", "allowed_languages": ["javascript"]}}
EOF
}
FNS='use env
use file
use codegen
async fn t(i) {
    let v = env.get("PATH")
    try { file.write("out_" + string(i) + ".txt", v) } catch (e) { }
    return 1
}
async fn c(i) {
    try { codegen.run("python", "print(1)") } catch (e) { }
    return 2
}'
# tally FILE: "N|MISMATCHED|EMPTY|RULES" over the RefusalAttestation events.
# The file reaches python as bytes on stdin, never as a path (a native
# Windows python cannot open an MSYS path).
TALLY_PY='
import json, sys
own = {"taint_tracking.sink_violation": "RATIONALE_TAINT", "codegen.allowed_languages": "RATIONALE_CODEGEN"}
n = bad = empty = 0; seen = set()
for line in sys.stdin.buffer:
    try:
        e = json.loads(line)
    except ValueError:
        continue
    if e.get("event_type") != "RefusalAttestation":
        continue
    n += 1
    r = e.get("rule_name", ""); ra = e.get("rationale", "")
    seen.add(r)
    if not ra:
        empty += 1
    elif own.get(r) != ra:
        bad += 1
sys.stdout.buffer.write(("%d|%d|%d|%s" % (n, bad, empty, ",".join(sorted(seen)))).encode("utf-8"))
'
tally() { python3 -I -c "$TALLY_PY" < "$1"; }

# ---- AT-00s: one refusal -------------------------------------------------------------
S="$TEST_TMP/single"; cfg "$S"
printf '%s\nmain {\n    let v = env.get("PATH")\n    try { file.write("o.txt", v) } catch (e) { }\n    print("DONE")\n}\n' "$FNS" > "$S/t.naab"
RC=0; OUT=$(cd "$S" && timeout 120s "$NAAB" run t.naab 2>&1) || RC=$?
T0=$(tally "$S/tele.jsonl" 2>/dev/null)
if grep -qx DONE <<<"$OUT" && [ "$T0" = "1|0|0|taint_tracking.sink_violation" ]; then
    pass AT-00s "CONTROL: a single refusal's attestation carries its own rationale"
else
    fail AT-00s "a lone refusal is not attested with its rationale; nothing below can be read" "rc=$RC tally=$T0"
    echo "Result: $PASS passed, $FAIL failed"; exit 1
fi

# ---- AT-00 / AT-01: concurrent refusals -------------------------------------------------
C="$TEST_TMP/conc"; cfg "$C"
# Rounds of 50 async calls: more live at once than the VM's 256 handle ranges
# is a runtime error, not this suite's subject.
printf '%s\nmain {\n    let round = 0\n    while round < 8 {\n        let fs = []\n        for i in 0..25 {\n            fs = fs + [t(round * 100 + i)]\n            fs = fs + [c(i)]\n        }\n        for f in fs { await f }\n        round = round + 1\n    }\n    print("DONE")\n}\n' "$FNS" > "$C/t.naab"
RC=0; OUT=$(cd "$C" && timeout 300s "$NAAB" run t.naab 2>&1) || RC=$?
T1=$(tally "$C/tele.jsonl" 2>/dev/null)
IFS='|' read -r N1 BAD1 EMPTY1 RULES1 <<<"$T1"
if grep -qx DONE <<<"$OUT" && [ "${N1:-0}" -ge 200 ] && [ "$RULES1" = "codegen.allowed_languages,taint_tracking.sink_violation" ]; then
    pass AT-00 "CONTROL: the concurrent program finishes and both rules are attested ($N1 attestations)"
else
    fail AT-00 "the concurrent run did not produce both rules' attestations" "rc=$RC tally=$T1"
fi
if [ "${N1:-0}" -ge 200 ] && [ "$BAD1" = 0 ] && [ "$EMPTY1" = 0 ]; then
    pass AT-01 "every attestation carries its own refusal's rationale"
else
    fail AT-01 "attestations carry another refusal's record" "of $N1: $BAD1 another rule's rationale, $EMPTY1 none"
fi

echo ""
echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
