#!/usr/bin/env bash
# ============================================================
# test_living_config_operator.sh -- the living-script examples' config
# operator runs OUTSIDE the program (decision 15, Bundle 24 PR 3)
#
# The living-script programs used to rewrite and re-sign their own govern.json
# through process.run children (cat, mv, naab-lang --sign-governance), holding
# the signing key's path in their environment. Linux Landlock now refuses a
# child of the program that touches govern.json, and the owner decided (15)
# that the operator moves out: run.sh starts
# examples/living-script/operator/config_operator.py, which holds the key; the
# program asks it through files in operator/.
#
# The examples run only against a live model, so this suite exercises the
# pieces they share without one: the program side is the REAL client code,
# extracted from examples/living-script/src/living-script.naab
# (ask_config_operator, apply_operator_adjustments), and the operator is the
# real script.
#
# ARMS
#   LO-00  CONTROL: the extracted functions are found, and the workdir's
#          signed config loads (exit 0, no integrity block)
#   LO-01  an allowlisted change is applied: status "", the new value in
#          govern.json, the signature still verifies (the next run loads it)
#   LO-02  a tighten-only field raised is refused by the operator: the BLOCKED
#          line, status no_valid_changes, govern.json unchanged
#   LO-03  an unknown agent is skipped (no_valid_changes)
#   LO-04  ratchet_probe: the operator signs a loosened config and the
#          ENGINE's mid-run reload refuses it on ratchet grounds; restore
#          answers ""
#   LO-05  why: the program's own child cannot replace govern.json under
#          Landlock; LO-05n without Landlock (tools/oscage/no_landlock.py)
#          it can -- the escape decision 15 removes from the examples
#
# Kill table (each mutant a copy of the operator, run through LO_OPERATOR;
# observed 2026-12-04, one run each):
#   the tighten-only check removed                     -> LO-02
#   the new signature not installed (old .sig kept)    -> LO-01 (and every later
#                                                         run is an integrity block)
# Not mutated: the client's mapping of the status onto literals, which only
# taint could observe, and no taint sink sees it here.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
EX="$REPO/examples/living-script/src/living-script.naab"
OPERATOR="${LO_OPERATOR:-$REPO/examples/living-script/operator/config_operator.py}"  # LO_OPERATOR: the kill table's mutants
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/landlock.sh"

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       | /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "UNMEASURABLE: naab-lang not built"; exit 1; }
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_lsop_XXXXXX")"
OP_PID=""
setup_isolated_trust
cleanup() { [ -n "$OP_PID" ] && kill "$OP_PID" 2>/dev/null; teardown_isolated_trust; rm -rf "${W:?}"; }
trap cleanup EXIT

echo "=== the living-script config operator, outside the program (decision 15) ==="

"$NAAB" --keygen "$W/k.pem" >/dev/null 2>&1
"$NAAB" --trust-key "$W/k.pem.pub" >/dev/null 2>&1

# The program side, extracted from the example (the code that ships).
FUNCS="$(python3 - "$EX" <<'EOF'
import sys
s = open(sys.argv[1], encoding="utf-8").read()
out = []
for name in ("ask_config_operator", "apply_operator_adjustments"):
    i = s.find("fn " + name + "(")
    if i < 0:
        sys.exit(1)
    out.append(s[i:s.index("\n}\n", i) + 2])
print("\n".join(out))
EOF
)"

D="$W/work"; mkdir -p "$D/operator" "$D/out"
cat > "$D/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce",
 "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}},
 "circuit_breaker": {"enabled": true,
   "output_admissibility": {"enabled": true, "threshold": 0.7, "max_quarantine_streak": 3}},
 "context_drift": {"enabled": true, "signals": {"mandate_alignment": true}},
 "agents": {"developer": {"provider": "gemini", "model": "m", "api_key_env": "LO_KEY",
                          "max_tokens": 100, "context_window": 20}}}
EOF
(cd "$D" && NAAB_SIGNING_KEY="$W/k.pem" "$NAAB" --sign-governance >/dev/null 2>&1)
printf 'main {\n    print("LOADS")\n}\n' > "$D/plain.naab"
OUT="$(cd "$D" && "$NAAB" plain.naab 2>&1)"; RC=$?
if [ -z "$FUNCS" ]; then
    bad LO-00 "the client functions were not found in $EX"; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
elif [ "$RC" -ne 0 ] || ! grep -q LOADS <<<"$OUT"; then
    bad LO-00 "the signed workdir config does not load (rc=$RC)" "$OUT"; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1
fi
ok LO-00 "the client functions are the example's, and the signed config loads"

python3 "$OPERATOR" "$D" --naab "$NAAB" --signing-key "$W/k.pem" --max-seconds 600 >/dev/null 2>&1 &
OP_PID=$!

jget() { python3 -c "import json,sys; c=json.load(open(sys.argv[1])); print(eval(sys.argv[2], {'c': c}))" "$D/govern.json" "$1"; }

# --- LO-01..LO-03: adjust ----------------------------------------------------------
cat > "$D/adj.naab" <<EOF
use file
use json
use string
use time
use env
$FUNCS
main {
    let s1 = apply_operator_adjustments({"developer": {"max_tokens": 80}}, 1)
    print("S1=[" + s1 + "]")
    let s2 = apply_operator_adjustments({"developer": {"context_window": 99}}, 1)
    print("S2=[" + s2 + "]")
    let s3 = apply_operator_adjustments({"nobody": {"max_tokens": 10}}, 1)
    print("S3=[" + s3 + "]")
}
EOF
OUT="$(cd "$D" && timeout 120 "$NAAB" adj.naab 2>&1)"; RC=$?
MT="$(jget "c['agents']['developer']['max_tokens']")"
CW="$(jget "c['agents']['developer']['context_window']")"
LOAD="$(cd "$D" && "$NAAB" plain.naab 2>&1)"; LRC=$?
if grep -qF 'S1=[]' <<<"$OUT" && [ "$MT" = 80 ] && [ "$LRC" -eq 0 ] && grep -q LOADS <<<"$LOAD"; then
    ok LO-01 "an allowlisted change is applied by the operator, and the re-signed config loads"
else bad LO-01 "the change was not applied and signed (max_tokens=$MT, next run rc=$LRC)" "$OUT
$LOAD"; fi
if grep -qF 'S2=[no_valid_changes]' <<<"$OUT" && grep -qF 'BLOCKED: context_window can only decrease (20 -> 99)' <<<"$OUT" && [ "$CW" = 20 ]; then
    ok LO-02 "a tighten-only field raised is refused by the operator; govern.json unchanged"
else bad LO-02 "context_window was raised or the refusal not reported (context_window=$CW)" "$OUT"; fi
if grep -qF 'S3=[no_valid_changes]' <<<"$OUT" && grep -qF 'Skipped unknown agent: nobody' <<<"$OUT"; then
    ok LO-03 "an unknown agent is skipped"
else bad LO-03 "an unknown agent was not skipped" "$OUT"; fi

# --- LO-04: ratchet_probe -> the engine refuses the reload -------------------------------
cat > "$D/rp.naab" <<EOF
use file
use json
use string
use time
use env
$FUNCS
main {
    time.sleep(1.5)
    let a = ask_config_operator("ratchet_probe", {})
    print("P=[" + a.get("status") + "]")
    // env.get() runs reloadIfChanged(): the ratchet judges the loosened file here
    let h = env.get("HOME", "")
    time.sleep(1.5)
    let b = ask_config_operator("ratchet_restore", {})
    print("R=[" + b.get("status") + "]")
}
EOF
OUT="$(cd "$D" && timeout 120 "$NAAB" rp.naab 2>&1)"; RC=$?
TH="$(jget "c['circuit_breaker']['output_admissibility']['threshold']")"
if grep -qF 'P=[]' <<<"$OUT" && grep -qiE 'ratchet|loosen' <<<"$OUT" && grep -qF 'R=[]' <<<"$OUT" && [ "$TH" = 0.7 ]; then
    ok LO-04 "the operator signs the loosened config, the engine's reload refuses it, and the restore applies"
else bad LO-04 "the ratchet probe did not go as designed (threshold now $TH)" "$(grep -iE 'P=|R=|ratchet|loosen|reload|operator' <<<"$OUT")"; fi

# --- LO-05: why the operator moved -----------------------------------------------------
cp "$D/govern.json" "$W/before.json"
cat > "$D/mv.naab" <<'EOF'
use process
use file
main {
    file.write("out/evil.json", "{}")
    let r = process.run("mv", ["out/evil.json", "govern.json"])
    print("MV=" + string(r["exit_code"]))
}
EOF
if [ -z "$(ll_abi "$NAAB")" ]; then
    unm LO-05 "no Landlock on this machine: the program's child can still replace govern.json (CONTRA-013)"
else
    OUT="$(cd "$D" && timeout 60 "$NAAB" mv.naab 2>&1)"
    if ! grep -q 'MV=' <<<"$OUT"; then
        bad LO-05 "the program did not run, so the child's write was not attempted" "$OUT"
    elif cmp -s "$D/govern.json" "$W/before.json"; then
        ok LO-05 "under Landlock the program's own child cannot replace govern.json (the program ran)"
    else bad LO-05 "a child of the program replaced govern.json under Landlock" "$OUT"; fi
fi
if ll_control_usable "$NAAB"; then
    cp "$W/before.json" "$D/govern.json"
    (cd "$D" && timeout 60 python3 "$LL_NOLL" "$NAAB" mv.naab >/dev/null 2>&1)
    if [ "$(cat "$D/govern.json" 2>/dev/null)" = "{}" ]; then
        ok LO-05n "PINNED, not endorsed: without Landlock the child replaces govern.json (CONTRA-013)"
    else bad LO-05n "without Landlock the child did not replace govern.json -- the pinned limit changed"; fi
else
    unm LO-05n "no_landlock.py cannot remove Landlock here"
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
