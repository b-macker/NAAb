#!/usr/bin/env bash
# A327 (the owner's decisions of 2026-12-21): the settings #436 left out of the
# `extends` floor -- CDD, the circuit breaker and output admissibility, a
# same-named agent's settings, the simple checks' pattern lists,
# require_set_e and the webhook. tests/unit/extends_floor_rest_test.cpp reads
# the merged rules field by field; this suite checks the floor is tied to the
# reload ratchet's declared orders, and that two of the parts change what a
# run refuses.
#
#   ER-00   every fd() key in applyExtendsFloor's A327 part has a declared-order
#           row, and every directed context_drift / circuit_breaker / agents row
#           is named by an fd() or listed below with how it is floored
#   ER-00c  control: a row planted in a copy of the table is reported unnamed
#   ER-00d  control: an fd() key planted in a copy of the source is reported
#   ER-01   a parent's require_set_e refuses a child's shell block without set -e
#   ER-01p  control: the parent used directly refuses the same block
#   ER-01c  control: the child's own config alone runs it
#   ER-01s  control: under the child, a block with set -e runs
#   ER-02   a parent's no_debug_artifacts pattern refuses the child's block
#           although the child lists its own patterns
#   ER-02c  control: the child's own config alone runs it
#   ER-02s  control: the child's own pattern still refuses (it is kept)
#
# Kill table (each mutant built, the arm that turns red; observed 2026-12-21):
#   K1 floorSimplePatterns(no_debug_artifacts) removed -> ER-02 (and the unit test)
#   K2 require_set_e floor removed                      -> ER-01 (and the unit test)
#   ER-00's own failure modes are its planted controls: a directed row no fd()
#   names (ER-00c) and an fd() key with no row (ER-00d).
#   Not caught here: the child's `patterns` dropped instead of kept when the
#   parent uses the built-in list -- ER-02's parent lists its own, so that
#   branch never runs; the unit test's SimpleCheckPatternsAreKept catches it.
#   (the field-by-field mutants, 20 in all, are in the unit test's header)
#
# Usage: test_extends_floor_rest.sh [path/to/naab-lang]. Exit 1 on any FAIL.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-${NAAB:-$ROOT/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_efr_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | tail -6 | sed 's/^/       -> /'; }

[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }
V=$("$NAAB" --version 2>&1 || true); grep -q "^naab-lang " <<<"$V" || { echo "UNMEASURABLE: $NAAB is not naab-lang"; exit 1; }

# --- ER-00: the floor against the declared-order table -----------------------
# Rows floored without an fd() call, each with how:
#   context_drift.enabled, context_drift.reality_checkpoint.enabled,
#   circuit_breaker.enabled -- the switch: an enabled parent's whole section
#     is taken when the child's is off (floorContextDrift/floorCircuitBreaker)
#   agents.<name>.output_contract.required_fields -- unionInto (a superset)
CHECKER="$W/er00.py"
cat > "$CHECKER" <<'PY'
import re, sys
src = open(sys.argv[1], encoding="utf-8", errors="replace").read()
inc = open(sys.argv[2], encoding="utf-8", errors="replace").read()
start = src.find("A327 (the owner's decisions of 2026-12-21)")
end = src.find("bool GovernanceEngine::applyExtendsFloor(", start)
if start < 0 or end < 0:
    print("UNMEASURABLE: the A327 floor section was not found"); sys.exit(2)
named = set(re.findall(r'\bfd\("([^"]+)"', src[start:end]))
rows = dict(re.findall(r'\{"([^"]+)", DeclaredOrder::(\w+)', inc))
handled = {"context_drift.enabled", "context_drift.reality_checkpoint.enabled",
           "circuit_breaker.enabled", "agents.<name>.output_contract.required_fields"}
bad = 0
if len(named) < 10:
    print("UNMEASURABLE: only %d fd() keys read" % len(named)); sys.exit(2)
for k in sorted(named):
    if k not in rows:
        print("NO ROW: %s" % k); bad += 1
    elif rows[k] in ("Fixed", "Present"):
        print("NOT DIRECTED: %s (%s)" % (k, rows[k])); bad += 1
for k, o in sorted(rows.items()):
    if not re.match(r"(context_drift|circuit_breaker|agents)\.", k): continue
    if o in ("Fixed", "Present"): continue
    if k not in named and k not in handled:
        print("UNNAMED: %s (%s)" % (k, o)); bad += 1
print("fd keys %d, directed rows checked %d" % (len(named), sum(
    1 for k, o in rows.items() if re.match(r"(context_drift|circuit_breaker|agents)\.", k)
    and o not in ("Fixed", "Present"))))
sys.exit(1 if bad else 0)
PY
SRC="$ROOT/src/runtime/governance_config.cpp"; INC="$ROOT/src/runtime/ratchet_declared_orders.inc"
RC=0; OUT=$(python3 "$CHECKER" "$SRC" "$INC" 2>&1) || RC=$?
if [ "$RC" = 0 ]; then pass ER-00 "every directed CDD/breaker/agent row is floored ($(tail -1 <<<"$OUT"))"
else fail ER-00 "the floor and the declared orders disagree (rc=$RC)" "$OUT"; fi
cp "$INC" "$W/planted.inc"
printf '{"context_drift.planted_key", DeclaredOrder::Higher, nullptr, nullptr},\n' >> "$W/planted.inc"
RC=0; OUT=$(python3 "$CHECKER" "$SRC" "$W/planted.inc" 2>&1) || RC=$?
if [ "$RC" = 1 ] && grep -qF "UNNAMED: context_drift.planted_key" <<<"$OUT"; then pass ER-00c "a planted row is reported"
else fail ER-00c "a planted row was not reported (rc=$RC)" "$OUT"; fi
sed 's|fd("context_drift.coherence_threshold"|fd("context_drift.no_such_row"|' "$SRC" > "$W/planted.cpp"
RC=0; OUT=$(python3 "$CHECKER" "$W/planted.cpp" "$INC" 2>&1) || RC=$?
if [ "$RC" = 1 ] && grep -qF "NO ROW: context_drift.no_such_row" <<<"$OUT"; then pass ER-00d "a planted fd() key is reported"
else fail ER-00d "a planted fd() key was not reported (rc=$RC)" "$OUT"; fi

# --- behaviour ---------------------------------------------------------------
E='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true}},"languages":{"allowed":["shell"]'
run() { RC=0; OUT=$(cd "$1" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?; }
# mk NAME PARENT_EXTRA CHILD_EXTRA PROGRAM -- a child extending a parent, and
# beside it NAME_alone (the child's config without extends) and NAME_parent
mk() { local d="$W/$1"; mkdir -p "$d/policies" "$W/$1_alone" "$W/$1_parent"
    printf '{%s%s}\n' "$E" "$2" > "$d/policies/base.json"
    printf '{%s%s,"extends":"./policies/base.json"}\n' "$E" "$3" > "$d/govern.json"
    printf '{%s%s}\n' "$E" "$3" > "$W/$1_alone/govern.json"
    printf '{%s%s}\n' "$E" "$2" > "$W/$1_parent/govern.json"
    for x in "$d" "$W/$1_alone" "$W/$1_parent"; do printf "$4" > "$x/p.naab"; done; }
# $E leaves "languages" open: each extra closes it

# Can a <<sh>> block run here at all? Asked with shell granted and nothing
# restricted, so only the executor can fail: build-windows registers none. The
# controls that need a block to RUN (ER-01c, ER-01s, ER-02c) read UNMEASURABLE
# then, never PASS or FAIL; the refusal arms are judged before anything runs and
# still assert their rule. ER_SIMULATE_UNVIABLE=shell checks that branch here.
SH_OK=1; mkdir -p "$W/probe_sh"; printf '{%s}}\n' "$E" > "$W/probe_sh/govern.json"
printf 'main {\n    let r = <<sh\necho SH_VIABLE_OK\n>>\n    print("R=" + r)\n}\n' > "$W/probe_sh/p.naab"
run "$W/probe_sh"; { [ "$RC" = 0 ] && grep -qF R=SH_VIABLE_OK <<<"$OUT" && [[ ",${ER_SIMULATE_UNVIABLE:-}," != *,shell,* ]]; } || SH_OK=0
[ $SH_OK = 0 ] && echo "  (no <<sh>> block runs here: rc=$RC; the controls that need one are UNMEASURABLE)"

NOSETE='main {\n    let r = <<sh\necho ER_RAN_MARK\n>>\n    print("R=" + r)\n}\n'
SETE='main {\n    let r = <<sh\nset -e\necho ER_RAN_MARK\n>>\n    print("R=" + r)\n}\n'
# require_set_e sits inside "languages", which $E leaves open
mk er01 ',"per_language":{"shell":{"require_set_e":"hard"}}}' \
        ',"per_language":{"shell":{"require_set_e":false}}}' "$NOSETE"
run "$W/er01"
if [ "$RC" = 3 ] && grep -qF "require_set_e" <<<"$OUT" && ! grep -qF "R=ER_RAN_MARK" <<<"$OUT"; then pass ER-01 "the parent's require_set_e refuses the child's block"
else fail ER-01 "the child ran a block without set -e (rc=$RC)" "$OUT"; fi
run "$W/er01_parent"
if [ "$RC" = 3 ] && grep -qF "require_set_e" <<<"$OUT"; then pass ER-01p "the parent alone refuses it"
else fail ER-01p "the parent alone did not refuse (rc=$RC)" "$OUT"; fi
if [ $SH_OK = 0 ]; then unm ER-01c "needs a <<sh>> block to run"; unm ER-01s "needs a <<sh>> block to run"; else
run "$W/er01_alone"
if [ "$RC" = 0 ] && grep -qF "R=ER_RAN_MARK" <<<"$OUT"; then pass ER-01c "the child's own config runs it"
else fail ER-01c "the child's own config did not run it (rc=$RC)" "$OUT"; fi
printf "$SETE" > "$W/er01/p.naab"; run "$W/er01"
if [ "$RC" = 0 ] && grep -qF "R=ER_RAN_MARK" <<<"$OUT"; then pass ER-01s "under the child, a block with set -e runs"
else fail ER-01s "a block with set -e did not run under the child (rc=$RC)" "$OUT"; fi
fi

DBG='main {\n    let r = <<sh\necho ZZPARENTDBG\n>>\n    print("R=" + r)\n}\n'
CDBG='main {\n    let r = <<sh\necho ZZCHILDDBG\n>>\n    print("R=" + r)\n}\n'
mk er02 '},"code_quality":{"no_debug_artifacts":{"level":"hard","patterns":["ZZPARENTDBG"]}}' \
        '},"code_quality":{"no_debug_artifacts":{"level":"hard","patterns":["ZZCHILDDBG"]}}' "$DBG"
run "$W/er02"
if [ "$RC" = 3 ] && grep -qF "no_debug_artifacts" <<<"$OUT" && ! grep -qF "R=ZZPARENTDBG" <<<"$OUT"; then pass ER-02 "the parent's pattern refuses the child's block"
else fail ER-02 "the child ran a block the parent's pattern matches (rc=$RC)" "$OUT"; fi
if [ $SH_OK = 0 ]; then unm ER-02c "needs a <<sh>> block to run"; else
run "$W/er02_alone"
if [ "$RC" = 0 ] && grep -qF "R=ZZPARENTDBG" <<<"$OUT"; then pass ER-02c "the child's own config runs it"
else fail ER-02c "the child's own config did not run it (rc=$RC)" "$OUT"; fi
fi
printf "$CDBG" > "$W/er02/p.naab"; run "$W/er02"
if [ "$RC" = 3 ] && grep -qF "no_debug_artifacts" <<<"$OUT"; then pass ER-02s "the child's own pattern still refuses"
else fail ER-02s "the child's own pattern no longer refuses (rc=$RC)" "$OUT"; fi

echo
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
