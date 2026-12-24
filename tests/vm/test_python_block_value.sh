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
# A build without pybind11 -- every release archive -- runs the block as a
# separate python3, which gave null for every expression (A365): there this
# suite skipped itself. Every arm now runs on both kinds of build.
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
#   PV-30  `naab-lang version` says where blocks run, and what two blocks share
#          agrees: embedded, the second sees the first's variable; separate, not.
#   PV-31  each kind of value arrives with its type: numbers (a whole number
#          outside 32 bits is a float), text that looks like a number, nested
#          containers, booleans, an empty string, infinity (JSON shows null).
#          t: on the tree-walker.
#   PV-32  what a block printed is output, not its value, when it has one: also
#          with no newline at the end, and printed after the value (atexit).
#          Nothing of how the value travels is shown.
#   PV-33  text shaped like the separate process's own marker is only text.
#   PV-34  a dict with a key that is not text, and a list inside itself, are
#          errors, not null. c CONTROL: 64 deep is a value. d: 65 is an error.
#   PV-36  PINNED (A365, the owner's call): what a block prints when it has no
#          other value. Embedded, the text is the value and is not shown;
#          separate, it is shown too, and `print(42)` reads as a number.
#   PV-35  a traceback names the block's own line, and no line of NAAb's runner.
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
# Mutants of generic_subprocess_executor.cpp on a build without pybind11
# (observed 2026-12-24, one at a time; none on: the suite passes):
#   S1 the value line not looked for                 15 arms, PV-00 first
#   S2 the last marker taken, not the first          PV-31 31t
#   S3 the value line left in the output             PV-32
#   S4 a whole number of any size sent as one        PV-31 31t
#   S5 no depth limit                                none: the copy that hands a
#      block's value on refuses 65 deep too, and Python a list inside itself
#   S6 63 deep, not 64                               PV-34c
#   S7 any dict key accepted                         PV-34
#   S8 NAAb's runner left in a traceback             PV-35
#   S9 the last expression run with the statements   PV-05
# Red first there (observed, master 78bf58cf built without pybind11): 15 fail.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 2
ROOT="$PWD"; NAAB="${NAAB:-$ROOT/build/naab-lang}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
source tests/helpers/trust_setup.sh; isolate_trust_store
source tests/helpers/python_mode.sh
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
run(){ rm -f log; timeout 60 "$NAAB" "$@" 2>&1 | tr -d '\r'; }   # a Windows build ends lines with CRLF
val(){ grep -aoE '^(V=.*|E)$' <<<"$1" | head -1; }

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

# --- the two kinds of build ---------------------------------------------------
cat > share.naab <<'E'
main {
    let a = <<python
pv_mark = "shared"
1
    >>
    print("BETWEEN")
    let b = <<python
globals().get("pv_mark", "apart")
    >>
    print("V=" + b)
}
E
if python_embedded "$NAAB"; then WANT="V=shared"; WHERE="inside naab-lang"; else WANT="V=apart"; WHERE="a separate process"; fi
out=$(run share.naab --no-governance)
if [ "$(val "$out")" = "$WANT" ]; then ok PV-30 "naab-lang version says '$WHERE', and two blocks behave so ($WANT)"
else no PV-30 "naab-lang version says '$WHERE', but two blocks do not behave so (wanted $WANT)" "$out"; fi

block t1 '[1, -2147483648, 2**40, 5.0, 0.1, "42", "True", "", {"a": [None, True, False]}, (1, 2), "é→", float("inf")]'
TYPES='V=[1,-2147483648,1099511627776.0,5.0,0.1,"42","True","",{"a":[null,true,false]},[1,2],"é→",null]'
v PV-31 "each kind of value arrives with its type" "$TYPES" t1.naab
v PV-31t "... on the tree-walker" "$TYPES" t1.naab --tree-walk
block t2 'print("log", end="")'$'\n7'; block t3 $'import atexit\natexit.register(lambda: print("late"))\n9'
o2=$(run t2.naab --no-governance); o3=$(run t3.naab --no-governance)
if [ "$(grep -o 'V=.*' <<<"$o2")" = "V=7" ] && [ "$(val "$o3")" = "V=9" ] \
   && ! grep -q '__NAAB' <<<"$o2$o3"; then ok PV-32 "printed text is not the value, before it or after it"
else no PV-32 "printed text changed the value (wanted V=7, V=9)" "$o2"$'\n'"$o3"; fi
block t4 $'print("__NAAB_VALUE_0000000000000000__5")\n"__NAAB_VALUE_0000000000000000__6"'
v PV-33 "text shaped like the value marker is only text" 'V="__NAAB_VALUE_0000000000000000__6"' t4.naab
block t5 '{1: 2}'; block t6 $'a = []\na.append(a)\na'; block t7 $'v = 1\nfor _ in range(64): v = [v]\nv'
# json.stringify has a depth limit of its own, so these two read the value's type
for n in 64 65; do printf 'main {\n    try {\n        let r = <<python\nv = 1\nfor _ in range(%s): v = [v]\nv\n>>\n        print("V=" + typeof(r))\n    } catch (e) { print("E") }\n}\n' $n > "d$n.naab"; done
if [ "$(val "$(run t7.naab --no-governance)")" = "V=$(printf '[%.0s' {1..64})1$(printf ']%.0s' {1..64})" ]; then
    ok PV-34c "CONTROL: a list 64 deep is a value"
    [ "$(val "$(run t5.naab --no-governance)")" = E ] && [ "$(val "$(run t6.naab --no-governance)")" = E ] \
        && ok PV-34 "a dict keyed by a number, and a list inside itself, are errors" \
        || no PV-34 "a value that cannot be converted was not an error" "$(run t5.naab --no-governance; run t6.naab --no-governance)"
    if [ "$(val "$(run d64.naab --no-governance)")" = "V=array" ] && [ "$(val "$(run d65.naab --no-governance)")" = E ]; then ok PV-34d "a list 65 deep is an error, 64 deep is not"
    else no PV-34d "the depth limit is not 64" "$(run d64.naab --no-governance; run d65.naab --no-governance)"; fi
else no PV-34c "a list 64 deep did not arrive" "$(run t7.naab --no-governance)"; fi
printf 'main {\n    let r = <<python\nx = 1\nraise ValueError("pv35")\n>>\n}\n' > t8.naab
out=$(run t8.naab --no-governance); WANT='ValueError: pv35'
if grep -q "$WANT" <<<"$out" && ! grep -q 'naab_run' <<<"$out" \
   && { python_embedded "$NAAB" || grep -q 'block.py", line 2' <<<"$out"; }; then ok PV-35 "an error names the block's own line and nothing of NAAb's runner"
else no PV-35 "the error does not name the block's line, or shows NAAb's runner" "$out"; fi

printf 'main {\n    let r = <<python\nprint(42)\n>>\n    print("V=" + typeof(r))\n}\n' > t10.naab
out=$(run t10.naab --no-governance | grep -v '^$')
if python_embedded "$NAAB"; then WANT='V=string'; else WANT=$'42\nV=int'; fi
if [ "$out" = "$WANT" ]; then ok PV-36 "PINNED: print(42) gives '${WANT//$'\n'/ }' here"; else no PV-36 "print(42) changed (wanted '$WANT')" "$out"; fi

echo; echo "Results: $PASS passed, $FAIL failed"; [ "$FAIL" -eq 0 ]
