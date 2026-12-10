#!/usr/bin/env bash
# ============================================================
# test_taint_path_refusal.sh -- at a taint refusal, where the untrusted data
# came from (Bundle 22 PR 3, item 3)
#
# WHAT IS PINNED
#
# A taint refusal said a value "contains untrusted data and reached sink X" --
# true, and of little help when the value travelled through two functions. Now
# the refusal also shows the static value flow that ends at the refused line,
# from the analysis `naab-gov taint` runs (src/interpreter/taint_flow.cpp), over
# exactly the text the run parsed: its origin, the sink and line, the function
# and the call that reached it. Names and line numbers only, never a value, and
# labelled as the static report, not a trace of the run. Shown only where the
# report has a value flow at that line (premise 4: the report and the run can
# disagree); shown once per refusal episode, like the rest of a refusal's help.
#
#   TP-00  CONTROL: a refusal inside an imported module, where the report
#          follows no value flow to that line: refused, and no path shown
#   TP-01  a refusal in the program shows the path: origin and its line, the
#          sink and its line, the function, the call that reached it; above
#          the generic help
#   TP-02  the same refusal again does not repeat the path; TP-02c a changed
#          origin line is a new fact and is shown
#   TP-03  display only: the telemetry rows and the JSON report do not hold the
#          path (they keep the refusal's own message), PINNED
#   TP-04  no value: the environment value read is never printed
#
# Kill table (each mutant applied alone, naab-lang and naab-gov rebuilt, this
# suite run; observed 2026-12-10 on the default build):
#   P-M1  no provider registered                  -> TP-01 TP-02 TP-02c TP-03 red
#   P-M2  the path not counted as shown           -> TP-02 red
#   P-M3  the path printed after the generic help -> TP-01 red
# On master's engine (`e63bc607`, observed 2026-12-10): TP-01, TP-02, TP-02c
# and TP-03 fail; the controls TP-00 and TP-04 pass on both. (TP-02 passed on
# master in its first form -- a build that never shows a path never repeats
# one -- so it now requires the first refusal to have shown it.)
#
# Not covered: a flow the report over-reports where the run refuses nothing
# (no refusal, so nothing is shown), and the tree-walker's expression path,
# which runs only under audit and off.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_taintpath_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }

echo "=== test_taint_path_refusal.sh ==="
if [ ! -x "$NAAB" ]; then
    echo "  UNMEASURABLE: naab-lang not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

MARK="tp-value-$$-$RANDOM"
export NAAB_TP_VALUE="$MARK"
cfg() {
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"filesystem": {"mode": "write"}},
 "taint_tracking": {"enabled": true, "sources": ["env.get"], "sinks": ["file.write"], "level": "hard"}${2:-}}
EOF
}
prog() {   # the origin on line $2 (6 by default). The padding is built in a
    # loop: a command substitution strips trailing newlines, and the first
    # version of this helper produced no padding at all (TP-02c then measured
    # an unchanged program).
    local pad="" i=6
    while [ "$i" -lt "${2:-6}" ]; do pad="$pad"$'\n'; i=$((i + 1)); done
    printf 'fn save(v) {\n    file.write("out.txt", v)\n}\n\nmain {\n%s    let home = env.get("NAAB_TP_VALUE")\n    save(home)\n}\n' "$pad" > "$1/app.naab"
}
runp() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" run "${2:-app.naab}" 2>/dev/null) || RC=$?; }
has() { grep -qF -- "$2" <<<"$1"; }
before() { awk -v a="$1" -v b="$2" 'index($0,a)&&!sa{sa=NR} index($0,b)&&!sb{sb=NR} END{exit !(sa&&sb&&sa<sb)}' <<<"$3"; }
LBL='Where the untrusted data comes from'

# ---- TP-00 CONTROL: a module's refusal ----------------------------------------------
M="$TEST_TMP/m"; mkdir -p "$M"; cfg "$M"
printf 'export fn save(v) {\n    file.write("out.txt", v)\n}\n' > "$M/lib.naab"
printf 'import "lib.naab" as lib\n\nmain {\n    let home = env.get("NAAB_TP_VALUE")\n    lib.save(home)\n}\n' > "$M/app.naab"
runp "$M"
if [ "$RC" = 3 ] && has "$OUT" 'Taint tracking violation' && ! has "$OUT" "$LBL"; then
    pass TP-00 "CONTROL: a refusal the static report does not follow shows no path"
else
    fail TP-00 "a path was shown where the report follows no value flow, or nothing was refused" "rc=$RC"
fi

# ---- TP-01 / TP-02 / TP-02c --------------------------------------------------------------
A="$TEST_TMP/a"; mkdir -p "$A"; cfg "$A"; prog "$A"
runp "$A"; R1=$RC; O1=$OUT; runp "$A"; R2=$RC; O2=$OUT
if [ "$R1" = 3 ] && has "$O1" "$LBL" && \
   has "$O1" "env.get at line 6 reaches 'file.write' at line 2, in function save, called from main at line 7" && \
   has "$O1" "static report" && before "$LBL" '  Help:' "$O1"; then
    pass TP-01 "the refusal shows the static path (origin, sink, function, the call), above the generic help"
else
    fail TP-01 "no static path, or in the wrong place" "rc=$R1 $(grep -A1 "$LBL" <<<"$O1" | tail -1)"
fi
# The first refusal must have shown the path: "not repeated" is otherwise
# true of a build that never shows one (it passed on master that way).
if [ "$R2" = 3 ] && has "$O1" "$LBL" && ! has "$O2" "$LBL"; then
    pass TP-02 "the same refusal again does not repeat the path"
else
    fail TP-02 "the path was shown twice" "rc=$R2"
fi
prog "$A" 9; runp "$A"
if [ "$RC" = 3 ] && has "$OUT" "env.get at line 9 reaches 'file.write' at line 2"; then
    pass TP-02c "a changed origin is a new fact, and is shown"
else
    fail TP-02c "a new path was not shown" "rc=$RC"
fi

# ---- TP-03 display only ---------------------------------------------------------------------
T="$TEST_TMP/t"; mkdir -p "$T"
cfg "$T" ', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true}}, "governance": {"report_json": "report.json"}'
prog "$T"; runp "$T"; TO=$OUT
if [ "$RC" = 3 ] && has "$TO" "$LBL" && grep -qF 'Taint tracking violation' "$T/tele.jsonl" 2>/dev/null && \
   ! grep -qF "$LBL" "$T/tele.jsonl" && [ -f "$T/report.json" ] && ! grep -qF "$LBL" "$T/report.json"; then
    pass TP-03 "the path is display only: telemetry and the report keep the refusal's own message (pinned)"
else
    fail TP-03 "the path reached the records, or nothing was recorded" "rc=$RC report=$([ -f "$T/report.json" ] && echo yes || echo no)"
fi

# ---- TP-04 no value -----------------------------------------------------------------------------
if ! has "$O1" "$MARK" && ! has "$TO" "$MARK"; then
    pass TP-04 "the value read from the environment is never printed"
else
    fail TP-04 "a tainted value reached the refusal text"
fi

echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
