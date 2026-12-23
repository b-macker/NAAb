#!/usr/bin/env bash
# test_python_block_value.sh -- a Python block's value, and what a failing block
# leaves behind (A346, A347).
#
# The embedded executor took the last LINE of a block as its value. An
# expression written over several lines -- a dict, a call -- gave null, silently,
# whenever anything came before it, NAAb's own variable bindings included.
# It also ran code again to read its error: a block whose statement raised ran
# its statements twice, and when the second run succeeded the error was lost
# and the block returned a value. And a block that raised never gave back the
# environment variables withheld from it, so the program lost them too.
#
#   PV-00  CONTROL: a one-line expression after a statement is the value.
#   PV-01  an expression over several lines after a statement. b: after a bound
#          variable. t: on the tree-walker.
#   PV-02  an expression after `;` on the last line. s: with a `;` after it too.
#   PV-03  a comment after the last expression.
#   PV-04  non-ASCII text before and inside the expression (the parser counts
#          columns in UTF-8 bytes).
#   PV-05  CONTROL: a block that ends in a statement is null; one that ends in
#          print() gives what it printed, over several lines too.
#   PV-10  a statement that raises ran once. t: on the tree-walker.
#   PV-11  a single expression that raises ran once.
#   PV-12  a SyntaxError raised while running (compile()) ran once.
#   PV-13  a block that would succeed the second time still fails.
#   PV-14  a block the parser refuses runs no part of itself.
#   PV-20  a variable withheld from a block (subprocess scrub, enforce) is back
#          after the block raised. c CONTROL: the block did not see it, and it
#          was there before. m: back after a value that cannot be converted.
#
# Side effects are read from a file the block appends to, never from an exit code.
#
# Kill table (mutants of src/runtime/python_c_executor.cpp, observed 2026-12-23,
# switched on one at a time in one scratch build; none on: the suite passes):
#   P1 a value over several lines not found          PV-01 01b 01t 04
#   P2 the parser's start column ignored             PV-02 02s 04
#   P3 its end ignored                               PV-02s
#   P4 the column counted in characters, not bytes   PV-04
#   P5 code run again to read its error              PV-10 10t 11 12 13
#   P6 the environment not put back after an error   PV-20 20m
#   P7 ... after a value that cannot be converted    PV-20m
#   P8 only the last expression run again            PV-11
# Red first (observed, master 3e6b4dfa): 13 arms fail, every control passes.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 2
ROOT="$PWD"; NAAB="${NAAB:-$ROOT/build/naab-lang}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
source tests/helpers/trust_setup.sh; isolate_trust_store
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; cd "$W" || exit 2
PASS=0; FAIL=0
ok(){ PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
no(){ FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; printf '%s\n' "${3:-}" | head -6 | cut -c1-200 | sed 's/^/       -> /'; }
# block NAME 'python source' [bindings]: a program that prints V=<value>, or E when it raised
block(){
    { echo 'use json'; echo 'main {'; echo '    let seen = [1, 2]'; echo '    try {'; echo "        let r = <<python${3:-}"
      printf '%s\n' "$2"; echo '        >>'; echo '        print("V=" + json.stringify(r))'
      echo '    } catch (e) { print("E") }'; echo '}'; } > "$1.naab"
}
run(){ rm -f log; timeout 60 "$NAAB" "$@" 2>&1; }
val(){ grep -aoE '^(V=.*|E)$' <<<"$1" | head -1; }

block probe '1 + 1'
if [ "$(val "$(run probe.naab --no-governance)")" != "V=2" ]; then
    echo "  SKIP [all] no embedded Python in this build: a <<python>> block has no value here"
    exit 0
fi
MARK='f = open("log", "a"); f.write("x"); f.close()'
v(){ # id text want file [flags]
    local id=$1 text=$2 want=$3 out; shift 3; out=$(run "$@" --no-governance)
    if [ "$(val "$out")" = "$want" ]; then ok "$id" "$text"; else no "$id" "$text: wanted $want" "$out"; fi; }
once(){ local id=$1 text=$2 out; shift 2; out=$(run "$@" --no-governance)
    if [ "$(val "$out")" = "E" ] && [ "$(cat log 2>/dev/null)" = "x" ]; then ok "$id" "$text"
    else no "$id" "$text: value '$(val "$out")', the block's mark '$(cat log 2>/dev/null)' (wanted one x)" "$out"; fi; }

block c1 $'x = 1\n{"a": x}';                 v PV-00 "CONTROL: a one-line expression after a statement" 'V={"a":1}' c1.naab
block m1 $'x = 1\n{\n    "a": x\n}';         v PV-01 "an expression over several lines after a statement" 'V={"a":1}' m1.naab
v PV-01t "... on the tree-walker" 'V={"a":1}' m1.naab --tree-walk
block m2 $'{\n    "n": len(seen)\n}' '[seen]'; v PV-01b "... after a bound variable" 'V={"n":2}' m2.naab
block s1 'x = 1; x + 1';                     v PV-02 "an expression after a semicolon" 'V=2' s1.naab
block s2 'x = 1; x;';                         v PV-02s "... with a semicolon after it too" 'V=1' s2.naab
block k1 $'x = 3\nx  # the value\n# end';    v PV-03 "a comment after the last expression" 'V=3' k1.naab
block u1 $'s = "é→"; [\n    "ß" + s,\n    len(s)\n]'; v PV-04 "non-ASCII text before and inside the expression" 'V=["ßé→",2]' u1.naab
block n1 $'x = 1\ny = 2'; block n2 $'print(\n    "p"\n)'
if [ "$(val "$(run n1.naab --no-governance)")" = "V=null" ] && [ "$(val "$(run n2.naab --no-governance)")" = 'V="p"' ]; then
    ok PV-05 "CONTROL: a statement gives null, print() what it printed"
else no PV-05 "a block ending in a statement or print() changed value" "$(run n1.naab --no-governance; run n2.naab --no-governance)"; fi

block r1 "$MARK"$'\nraise ValueError("no")\n1';   once PV-10 "a statement that raises runs once" r1.naab
once PV-10t "... on the tree-walker" r1.naab --tree-walk
block r2 '[open("log", "a").write("x"), int("no")]'; once PV-11 "a single expression that raises runs once" r2.naab
block r3 "$MARK"$'\ncompile("a b", "s", "eval")\n1'; once PV-12 "a SyntaxError raised while running does not run the block again" r3.naab
block r4 $'import os\nseen_before = os.path.exists("log")\n'"$MARK"$'\nif not seen_before:\n    raise ValueError("first")\n7'
once PV-13 "a block that would succeed the second time still fails" r4.naab
block r5 "$MARK"$'\nx = = 1\n1'; out=$(run r5.naab --no-governance)
if [ "$(val "$out")" = "E" ] && [ ! -e log ]; then ok PV-14 "a block the parser refuses runs no part of itself"
else no PV-14 "part of an unparseable block ran" "$out"; fi

mkdir gov; cat > gov/govern.json <<'E'
{"version": "4.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "languages": {"allowed": ["python"]},
 "capabilities": {"env_vars": {"blocked_subprocess_vars": ["NAAB_PV_VAR"]}}}
E
cat > gov/p.naab <<'E'
main {
    print("BEFORE=" + (env.get("NAAB_PV_VAR") ?? "gone"))
    let inside = <<python
import os
os.environ.get("NAAB_PV_VAR", "withheld")
    >>
    print("INSIDE=" + inside)
    try {
        let r = <<python
raise ValueError("no")
        >>
    } catch (e) { print("RAISED") }
    print("AFTER=" + (env.get("NAAB_PV_VAR") ?? "gone"))
    try {
        let r = <<python
loop = []
loop.append(loop)
loop
        >>
    } catch (e) { print("UNCONVERTED") }
    print("LAST=" + (env.get("NAAB_PV_VAR") ?? "gone"))
}
E
out=$(cd gov && NAAB_PV_VAR=kept timeout 60 "$NAAB" p.naab 2>&1)
has(){ grep -qxF -- "$1" <<<"$out"; }
if has "BEFORE=kept" && has "INSIDE=withheld" && has "RAISED" && has "UNCONVERTED"; then
    ok PV-20c "CONTROL: the variable is there, withheld from the block, and both blocks fail"
    has "AFTER=kept" && ok PV-20 "a withheld variable is back after the block raised" || no PV-20 "the program lost a variable a failed block was not shown" "$out"
    has "LAST=kept" && ok PV-20m "... and after a value that cannot be converted" || no PV-20m "the program lost it after a value that cannot be converted" "$out"
else no PV-20c "the fixture did not withhold the variable or a block did not fail" "$out"; fi

echo; echo "Results: $PASS passed, $FAIL failed"; [ "$FAIL" -eq 0 ]
