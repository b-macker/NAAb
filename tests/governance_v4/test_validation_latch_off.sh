#!/usr/bin/env bash
# ============================================================
# test_validation_latch_off.sh -- with S22 off, a recorded validation is
# still consumed, one per turn (A203, Bundle 22 PR 1)
#
# agent.record_validation() latches its result in one slot, which the next
# scored turn consumes. The latch was cleared only inside S22's own block, so
# with S22 (validation_outcome) switched off a failure stayed latched for the
# rest of the run, and every later pass was reported `applied: false`. S24
# keeps its own latch and consumes it whether or not it is on (test_claims.sh
# CL-13); this is the same rule for S22.
#
#   VL-00  CONTROL: S22 on -- send, fail, send, pass: the pass is applied and
#          the failure was charged
#   VL-01  S22 off -- the same sequence: the pass is applied
#   VL-02  S22 off charges nothing: no validation_outcome penalty on any turn
#   VL-03  CONTROL: S22 off, a pass recorded on an unconsumed failure (no send
#          between) is still not applied -- an unscored failure is never
#          replaced by a pass (25a052f30), whatever S22 says
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   M-L1  the S22-off branch removed (master's behaviour)     -> VL-01 red
#   M-L2  the S22-off branch charges the S22 penalty          -> VL-02 red
#   M-L3  recordValidationOutcome's unconsumed-failure guard removed -> VL-03 red
# On master (62ed81e8) VL-01 is red; the other arms pass there.
# ============================================================
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
TEST_TMP="$(mktemp -d)"

PASS_COUNT=0; FAIL_COUNT=0; SKIP_COUNT=0
pass() { PASS_COUNT=$((PASS_COUNT + 1)); echo "  PASS [$1] $2"; }
fail() { local d="${3:-}"; d="${d//$'\r'/\\r}"; FAIL_COUNT=$((FAIL_COUNT + 1)); echo "  FAIL [$1] $2${d:+ -- $d}"; }
skip() { SKIP_COUNT=$((SKIP_COUNT + 1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
STUB_STARTED=0
cleanup() {
    [ "$STUB_STARTED" = 1 ] && stop_stub >/dev/null 2>&1
    [ -n "${KEEP_TMP:-}" ] || rm -rf "$TEST_TMP"
}
trap cleanup EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }

echo "=== test_validation_latch_off.sh ==="

case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WINDOWS=1 ;; *) WINDOWS=0 ;; esac
[ -n "${WINDIR:-}" ] && WINDOWS=1
if [ "$WINDOWS" = 1 ]; then
    skip "VL-STUB" "stub-backed arms are not run on Windows (stub_platform.sh)"
    echo ""; echo "Results: $PASS_COUNT passed, $FAIL_COUNT failed, $SKIP_COUNT skipped"
    [ "$FAIL_COUNT" -eq 0 ]; exit $?
fi
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
export FAKE_KEY_VL="fake-key-latch"

cat > "$TEST_TMP/fx.json" <<'EOF'
{"responses": [{"content": "Working through the parser change now, step by step.", "input_tokens": 5, "output_tokens": 12},
               {"content": "Revised the parser change and reran the checks again.", "input_tokens": 5, "output_tokens": 12},
               {"content": "Another revision of the parser change is in place.", "input_tokens": 5, "output_tokens": 11}]}
EOF

# vrun DIR SIGNALS_JSON BODY: one run; prints the program's stdout.
vrun() {
    local d="$1" sig="$2" body="$3"
    mkdir -p "$d/stub"
    start_stub "$TEST_TMP/fx.json" "$d/stub" >/dev/null 2>&1 || { echo "STUB_FAIL"; return; }
    STUB_STARTED=1
    printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},\n "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true}},\n "behavioral_sequences": {"enabled": true}, "advisory_escalation": {"enabled": false},\n "context_drift": {"enabled": true, "level": "advisory", "check_interval_turns": 1, "adaptive_baseline_enabled": false,\n   "reality_checkpoint": {"enabled": false}, "signals": %s},\n "agents": {"worker": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:%s", "api_key_env": "FAKE_KEY_VL", "max_tokens": 100, "max_turns": 20, "retry": {"max_attempts": 1}}}}\n' \
        "$sig" "$STUB_PORT" > "$d/govern.json"
    printf 'use agent\nmain {\n    let h = agent.create("worker")\n%s\n    print("RUN_DONE")\n}\n' "$body" > "$d/p.naab"
    local out; out="$( (cd "$d" && timeout 120s "$NAAB" p.naab 2>"$d/err.txt") )"
    stop_stub; STUB_STARTED=0
    printf '%s' "$out"
}
# pens FILE: the analysed CDD_TURNs' penalties, joined (the file on stdin).
PENS_PY='
import json, sys
out = []
for line in sys.stdin.buffer:
    try:
        e = json.loads(line)
    except ValueError:
        continue
    if e.get("event_type") == "CDD_TURN" and e.get("analyzed") == "true":
        out.append(e.get("penalties_detail", ""))
sys.stdout.buffer.write(";".join(out).encode("utf-8"))
'
pens() { python3 -I -c "$PENS_PY" < "$1"; }

SEQ='    let r = agent.send(h, "fix the parser")
    let v1 = agent.record_validation(h, false, "test_parse failed")
    let r2 = agent.send(h, "try again")
    let v2 = agent.record_validation(h, true, "")
    print("APPLIED2=" + string(v2["applied"]))
    let r3 = agent.send(h, "and again")'
NOSEND='    let r = agent.send(h, "fix the parser")
    let v1 = agent.record_validation(h, false, "test_parse failed")
    let v2 = agent.record_validation(h, true, "")
    print("APPLIED2=" + string(v2["applied"]))'

# ---- VL-00 ------------------------------------------------------------------------
O0="$(vrun "$TEST_TMP/vl00" '{"validation_outcome": true}' "$SEQ")"
P0="$(pens "$TEST_TMP/vl00/tele.jsonl" 2>/dev/null)"
if grep -qx 'APPLIED2=true' <<<"$O0" && grep -q RUN_DONE <<<"$O0" && [[ "$P0" == *validation_outcome=* ]]; then
    pass VL-00 "CONTROL: with S22 on the failure is charged and the later pass applied"
else
    fail VL-00 "the sequence does not behave as S22 is documented to; nothing below can be read" "out=$(tr '\n' ' ' <<<"$O0") pens=$P0"
    echo ""; echo "Results: $PASS_COUNT passed, $FAIL_COUNT failed, $SKIP_COUNT skipped"; exit 1
fi

# ---- VL-01 / VL-02 ------------------------------------------------------------------
O1="$(vrun "$TEST_TMP/vl01" '{"validation_outcome": false}' "$SEQ")"
P1="$(pens "$TEST_TMP/vl01/tele.jsonl" 2>/dev/null)"
if grep -qx 'APPLIED2=true' <<<"$O1" && grep -q RUN_DONE <<<"$O1"; then
    pass VL-01 "with S22 off the failure is consumed at the next turn, and the later pass is applied"
else
    fail VL-01 "with S22 off the failure stayed latched" "out=$(tr '\n' ' ' <<<"$O1")"
fi
N1=$(grep -c '"event_type":"CDD_TURN"' "$TEST_TMP/vl01/tele.jsonl" 2>/dev/null)
if grep -q RUN_DONE <<<"$O1" && [[ "$P1" != *validation_outcome=* ]] && [ "${N1:-0}" -ge 2 ]; then
    pass VL-02 "with S22 off nothing is charged for the failure"
else
    fail VL-02 "S22 charged while switched off, or no turn was scored" "pens=$P1 turns=${N1:-0}"
fi

# ---- VL-03 ------------------------------------------------------------------------
O3="$(vrun "$TEST_TMP/vl03" '{"validation_outcome": false}' "$NOSEND")"
if grep -qx 'APPLIED2=false' <<<"$O3" && grep -q RUN_DONE <<<"$O3"; then
    pass VL-03 "CONTROL: a pass on an unconsumed failure is still not applied"
else
    fail VL-03 "a pass replaced an unscored failure" "out=$(tr '\n' ' ' <<<"$O3")"
fi

echo ""
echo "Results: $PASS_COUNT passed, $FAIL_COUNT failed, $SKIP_COUNT skipped"
[ "$FAIL_COUNT" -eq 0 ]
