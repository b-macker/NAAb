#!/usr/bin/env bash
# test_refusal_phase.sh -- a refusal record says whether it came BEFORE or
# AFTER the action it refused (A297).
#
# Every RefusalAttestation used to carry "execution_prevented": true, written
# unconditionally on each of enforce()'s refusal paths. That is false whenever
# the refusal came after the action ran: a contract's `ensures` is judged after
# the body, so a body that wrote a file before returning a breaking value left
# the file in place under a record saying execution was prevented (an external
# policy review's case, traced on master). Version 2 of the record carries
# "phase": before / after / unknown, and "execution_prevented" is true only for
# "before". A refusal no site marks reads "unknown" while the program runs --
# never "prevented" by default.
#
# Arms (each reads the run's RefusalAttestation and the side effect on disk):
#   RP-00  CONTROL  an attestation is written at all
#   RP-00v          ... as version 2
#   RP-01           requires broken: phase before, prevented, the body did not run
#   RP-01c CONTROL  requires met: the body runs and writes its file
#   RP-02           ensures broken after the body wrote a file: phase after,
#                   NOT prevented, and the file is there (the reviewer's case)
#   RP-03           a blocked path read: before, prevented
#   RP-04           a foreign result over limits.data.output_size: after (the
#                   block ran), not prevented
#   RP-05           a block over limits.timeout.per_block: after, not prevented
#   RP-05t          a block over limits.timeout.total_polyglot: after (judged by
#                   underBlockTimeLimit() itself, outside any marked check)
#   RP-06           a behavioural pattern completed by a post-call event (DECODE
#                   is recorded after the call): unknown, not prevented
#   RP-07           a static refusal (requirements.main_block): before, prevented
#   RP-08           the version-2 record verifies in the telemetry chain
#
# KILL TABLE (each mutant built, the suite run, the arms that FAILED; observed
# 2026-12-13 on this change):
#   K1  execution_prevented written true again ................ RP-02, 04, 05, 05t, 06
#   K2  currentRefusalPhase() ignores the explicit phase ....... RP-01, 02, 03, 04, 05, 07
#   K3  checkContractClauseFailed marks ensures Before ......... RP-02
#   K4  checkForeignResult (a block's value) unmarked .......... RP-04
#   K5  checkBlockTimeLimit marked Before ...................... RP-05
#   K5a the time limit's catch-path After scope removed ........ RP-05t
#   K6  an unmarked refusal while running reads Before ......... RP-06
#   K7  markProgramStarted() not called (the stage stays 0) .... RP-06
#   K8  checkPathAccessImpl marked After ....................... RP-03
#   K9  checkMainBlockRequired's Before mark removed ........... RP-07
#   SURVIVED, by reason: K5b, the normal-path After scope in underBlockTimeLimit()
#   removed. That path refuses the polyglot time total only when a block returns
#   normally having spent it, and the timer interrupts every block that runs past
#   what is left (a JavaScript and a shell block both took the catch path, observed),
#   so only a block finishing between the deadline and the interrupt reaches it --
#   a race no arm can set up. The scope stays: without it that refusal reads unknown.
#
# Usage: bash tests/governance_v4/test_refusal_phase.sh [path/to/naab-lang]
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-${NAAB:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS $1"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL $1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/      /' | head -12; }
skip() { SKIP=$((SKIP+1)); echo "  UNMEASURABLE $1"; }

if [ ! -x "$NAAB" ]; then
    echo "UNMEASURABLE: $NAAB not built"
    exit 1
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store

# run NAME POLICY_FRAGMENT PROGRAM -> OUT, RC, D (the arm's directory)
# Paths in govern.json are relative and every run cds into its directory
# (a native Windows binary cannot open an MSYS absolute path).
run() {
    local name="$1" frag="$2" prog="$3"
    D="$TMP/$name"; mkdir -p "$D/fx"
    cat > "$D/govern.json" <<EOF
{
  "mode": "enforce",
  "security": { "sandbox_level": "elevated" },
  $frag
  "telemetry": { "enabled": true, "output_file": "tele.jsonl",
                 "tamper_evidence": { "enabled": true, "algorithm": "sha256" } },
  "audit": { "provenance": { "enabled": true, "record_attestations": true } }
}
EOF
    if ! python3 -c 'import json,sys; json.load(sys.stdin.buffer)' < "$D/govern.json" 2>/dev/null; then
        OUT="__BADJSON__"; RC=99; return
    fi
    printf '%s\n' "$prog" > "$D/p.naab"
    OUT="$(cd "$D" && timeout 60 "$NAAB" run p.naab 2>&1)"; RC=$?
}

# The first RefusalAttestation's phase fields, as "VERSION PHASE PREVENTED RULE",
# or NONE. Reads bytes, writes bytes (a native Windows python would otherwise
# decode with cp1252 and end its line with CRLF).
att() {
    python3 - "$D/tele.jsonl" <<'PY'
import json, sys, os
p = sys.argv[1]
out = "NONE"
if os.path.exists(p):
    with open(p, "rb") as f:
        for raw in f:
            try:
                e = json.loads(raw)
            except Exception:
                continue
            if e.get("event_type") == "RefusalAttestation":
                out = "%s %s %s %s" % (e.get("attestation_version", "-"), e.get("phase", "-"),
                                       str(e.get("execution_prevented", "-")).lower(),
                                       e.get("rule_name", "-"))
                break
sys.stdout.buffer.write((out + "\n").encode())
PY
}

echo "=== refusal phase (A297) ==="

# --- contracts ---------------------------------------------------------------
# write(): a body that writes fx/body.txt, then returns n. Under requires the
# write must never happen; under ensures it already has.
P_CONTRACT='use file
fn write(n) {
    file.write("fx/body.txt", "the body ran")
    return n
}
main {
    let r = write(ARG)
    print("AFTER=" + r)
}'

run rp01c '"contracts": { "level": "hard", "functions": { "write": { "requires": ["n >= 0"] } } },' "${P_CONTRACT/ARG/4}"
if [ "$RC" = 0 ] && [ -f "$D/fx/body.txt" ] && grep -q 'AFTER=4' <<<"$OUT"; then
    pass "RP-01c CONTROL a call that meets requires runs and writes its file"
else
    fail "RP-01c CONTROL: requires met must run and write (rc=$RC)" "$OUT"
fi

run rp01 '"contracts": { "level": "hard", "functions": { "write": { "requires": ["n >= 0"] } } },' "${P_CONTRACT/ARG/-1}"
A="$(att)"
if [ "$A" = NONE ]; then
    fail "RP-00 CONTROL no RefusalAttestation was written (rc=$RC)" "$OUT"
else
    pass "RP-00 CONTROL the refusal wrote an attestation"
fi
case "$A" in
    2\ *) pass "RP-00v the attestation is version 2" ;;
    *)    fail "RP-00v the attestation is not version 2: $A" ;;
esac
if [ "$RC" = 3 ] && [ ! -f "$D/fx/body.txt" ] && [[ "$A" == "2 before true "* ]]; then
    pass "RP-01 requires broken: before, prevented, and the body never ran"
else
    fail "RP-01 requires: want rc 3, no file, '2 before true' (rc=$RC, file=$([ -f "$D/fx/body.txt" ] && echo yes || echo no), att=$A)" "$OUT"
fi

run rp02 '"contracts": { "level": "hard", "functions": { "write": { "ensures": ["result >= 0"] } } },' "${P_CONTRACT/ARG/-1}"
A="$(att)"
if [ "$RC" = 3 ] && [ -f "$D/fx/body.txt" ] && [[ "$A" == "2 after false "* ]]; then
    pass "RP-02 ensures broken after the body wrote its file: after, NOT prevented, the file stays"
else
    fail "RP-02 ensures: want rc 3, the file present, '2 after false' (rc=$RC, file=$([ -f "$D/fx/body.txt" ] && echo yes || echo no), att=$A)" "$OUT"
fi

# --- a path gate --------------------------------------------------------------
run rp03 '"capabilities": { "filesystem": { "mode": "write", "blocked_paths": ["vault/"] } },' 'use file
main {
    let s = file.read("vault/secret.txt")
    print("READ=" + s)
}'
mkdir -p "$D/vault"; echo "hidden" > "$D/vault/secret.txt"
OUT="$(cd "$D" && timeout 60 "$NAAB" run p.naab 2>&1)"; RC=$?
A="$(att)"
if [ "$RC" = 3 ] && ! grep -q 'READ=' <<<"$OUT" && [[ "$A" == "2 before true "* ]]; then
    pass "RP-03 a blocked path read: before, prevented"
else
    fail "RP-03 path gate: want rc 3, nothing read, '2 before true' (rc=$RC, att=$A)" "$OUT"
fi

# --- foreign blocks -------------------------------------------------------------
# A JavaScript block runs in process (QuickJS); a build without it cannot
# measure the two arms below.
run jsprobe '' 'main {
    let v = <<javascript
6 * 7
>>
    print("JS=" + v)
}'
if grep -q 'JS=42' <<<"$OUT"; then
    run rp04 '"limits": { "data": { "output_size": 20 } },' 'main {
    let s = <<javascript
"x".repeat(100)
>>
    print("LEN=" + string.length(s))
}'
    A="$(att)"
    if [ "$RC" = 3 ] && ! grep -q 'LEN=' <<<"$OUT" && [[ "$A" == "2 after false "* ]]; then
        pass "RP-04 a foreign result over the output cap: after (the block ran), not prevented"
    else
        fail "RP-04 output cap: want rc 3, '2 after false' (rc=$RC, att=$A)" "$OUT"
    fi

    run rp05 '"limits": { "timeout": { "per_block": 1 } },' 'main {
    let v = <<javascript
let t = Date.now(); while (Date.now() - t < 4000) {} ; 1
>>
    print("V=" + v)
}'
    A="$(att)"
    if [ "$RC" = 3 ] && ! grep -q 'V=' <<<"$OUT" && [[ "$A" == "2 after false "* ]]; then
        pass "RP-05 a block over its time limit: after, not prevented"
    else
        fail "RP-05 time limit: want rc 3, '2 after false' (rc=$RC, att=$A)" "$OUT"
    fi

    # The time TOTAL is judged by underBlockTimeLimit() itself, not by a
    # marked check: only the header's own After scope covers it.
    run rp05t '"limits": { "timeout": { "total_polyglot": 1 } },' 'main {
    let v = <<javascript
let t = Date.now(); while (Date.now() - t < 4000) {} ; 1
>>
    print("V=" + v)
}'
    A="$(att)"
    if [ "$RC" = 3 ] && ! grep -q 'V=' <<<"$OUT" && [[ "$A" == "2 after false "* ]]; then
        pass "RP-05t a block over the polyglot time total: after, not prevented"
    else
        fail "RP-05t time total: want rc 3, '2 after false' (rc=$RC, att=$A)" "$OUT"
    fi
else
    skip "RP-04 no JavaScript executor in this build (probe printed: $(head -c 120 <<<"$OUT"))"
    skip "RP-05 no JavaScript executor in this build"
    skip "RP-05t no JavaScript executor in this build"
fi

# --- a refusal no site marks --------------------------------------------------
# DECODE is recorded after the call returns, so the pattern completes after
# the second decode ran. No site marks that refusal: while the program runs it
# reads unknown.
run rp06 '"behavioral_sequences": { "enabled": true,
    "patterns": [ { "name": "dd", "level": "hard", "max_gap": 10,
                    "sequence": ["crypto.base64_decode", "crypto.base64_decode"] } ] },' 'use crypto
main {
    let a = crypto.base64_decode("aGVsbG8=")
    print("ONE")
    let b = crypto.base64_decode("aGVsbG8=")
    print("TWO")
}'
A="$(att)"
if [ "$RC" = 3 ] && grep -q '^ONE' <<<"$OUT" && [[ "$A" == "2 unknown false "* ]]; then
    pass "RP-06 a pattern completed by a post-call event: unknown, not prevented"
else
    fail "RP-06 unmarked runtime refusal: want rc 3, '2 unknown false' (rc=$RC, att=$A)" "$OUT"
fi

# --- a static refusal -----------------------------------------------------------
run rp07 '"requirements": { "main_block": "hard" },' 'fn helper() {
    return 1
}'
A="$(att)"
if [ "$RC" = 3 ] && [[ "$A" == "2 before true "* ]]; then
    pass "RP-07 a static refusal before anything runs: before, prevented"
else
    fail "RP-07 static: want rc 3, '2 before true' (rc=$RC, att=$A)" "$OUT"
fi

# --- the record is still sealed ---------------------------------------------------
D="$TMP/rp02"
V="$(cd "$D" && "$NAAB" --verify-telemetry-chain tele.jsonl 2>&1)"; VRC=$?
if [ "$VRC" = 0 ] && grep -q '"phase":"after"' "$D/tele.jsonl"; then
    pass "RP-08 the version-2 record verifies in the telemetry chain"
else
    fail "RP-08 the chain with a version-2 record did not verify (rc=$VRC)" "$V"
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
