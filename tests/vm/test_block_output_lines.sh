#!/usr/bin/env bash
# ============================================================
# test_block_output_lines.sh -- what a block prints beside its value (A226)
#
# THE DEFECTS
#
# (a) parsePolyglotOutput() rebuilt a block's printed lines by joining them
#     with "\n" and never put back the newline that ended the last one, so the
#     line ran into the program's next output. Observed on master e7603a44 with
#     TypeScript ("I0TS=null", tests/vm/test_typescript_value.sh TV-07) and
#     pinned in tests/unit/polyglot_output_test.cpp.
# (b) On the VM a shell block that printed a line and returned its value
#     through the __NAAB_RETURN__ sentinel lost the line: the VM parsed the
#     sentinel out of the block's stdout and dropped the rest, where the
#     tree-walker prints it. Observed on master e7603a44: VM printed "v=5",
#     the tree-walker "HELLO" then "v=5".
#
# THE FIX
#
# (a) each kept line keeps the newline it had; (b) the VM prints what the
# block printed beside its value, as the tree-walker does, and both end the
# last line: the shell executor trims the value's final newline before the
# parser sees it (endedLines()).
#
#   BO-00  CONTROL: a shell block with no sentinel -- its stdout is its value
#          and nothing else is printed (the fix does not print twice)
#   BO-01  VM: echo HELLO, then the sentinel -- HELLO and v=5 on their own lines
#   BO-02  tree-walker (audit): the same program prints the same lines
#   BO-03  VM: two lines before the sentinel, one after -- all three printed,
#          in order, each on its own line
#
# Kill table (run by hand; observed 2026-12-12, all four killed):
#   K1  the VM's sentinel route without the print (vm.cpp)          -> BO-01, BO-03
#   K2  parsePolyglotOutput() joining without the last newline       -> BO-01, BO-02
#   K3  the VM's route printing the whole stdout, sentinel included  -> BO-01, BO-03
#   K4  endedLines() returning its input unchanged (json_result_parser.h)
#                                                                    -> BO-03
#
# Needs a shell executor (not registered on build-windows): UNMEASURABLE there.
# ============================================================

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB:-${1:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

echo "=== What a block prints beside its value (A226) ==="
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store                 # unsigned configs; no key installed here
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_blockout_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2 -- UNMEASURABLE"; }

# run ID MODE PROGRAM [FLAGS] -> OUT (program output, governance lines dropped), RC
run() {
    local d="$W/$1"; mkdir -p "$d"
    printf '{"mode": "%s", "security": {"sandbox_level": "elevated"}}\n' "$2" > "$d/govern.json"
    printf '%s\n' "$3" > "$d/p.naab"
    RC=0; OUT=$(cd "$d" && timeout 120s "$NAAB" run ${4:-} p.naab 2>/dev/null) || RC=$?
    OUT=$(grep -v -E '^\[governance\]|^-- |^AUDIT' <<<"$OUT" | tr -d '\r')
}

run BO-00 enforce 'main {
    let v = <<shell
echo PLAIN
>>
    print("v=" + v)
}'
if [ "$RC" -ne 0 ] && grep -q 'No executor found\|not available' <<<"$OUT"; then
    for a in BO-00 BO-01 BO-02 BO-03; do skip "$a" "no shell executor on this build"; done
    echo ""; echo "Results: 0 passed, 0 failed, $SKIP unmeasurable"; exit 0
fi
if [ "$RC" -eq 0 ] && [ "$OUT" = "v=PLAIN" ]; then
    pass BO-00 "CONTROL: a block's stdout as its value is printed once, by the program"
else fail BO-00 "expected exactly v=PLAIN (rc=$RC)" "$OUT"; fi

PROG='main {
    let v = <<shell
echo HELLO
echo "__NAAB_RETURN__:5"
>>
    print("v=" + v)
}'
EXPECT=$'HELLO\nv=5'
run BO-01 enforce "$PROG"
if [ "$RC" -eq 0 ] && [ "$OUT" = "$EXPECT" ]; then
    pass BO-01 "VM: the line the block printed, then the program's, each on its own line"
else fail BO-01 "expected HELLO then v=5 (rc=$RC)" "$OUT"; fi

run BO-02 audit "$PROG" --tree-walk
if [ "$RC" -eq 0 ] && [ "$OUT" = "$EXPECT" ]; then
    pass BO-02 "tree-walker: the same lines"
else fail BO-02 "expected HELLO then v=5 (rc=$RC)" "$OUT"; fi

run BO-03 enforce 'main {
    let v = <<shell
echo ONE
echo TWO
echo "__NAAB_RETURN__:7"
echo THREE
>>
    print("v=" + v)
}'
if [ "$RC" -eq 0 ] && [ "$OUT" = $'ONE\nTWO\nTHREE\nv=7' ]; then
    pass BO-03 "VM: every line around the sentinel printed, in order"
else fail BO-03 "expected ONE TWO THREE v=7 (rc=$RC)" "$OUT"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
