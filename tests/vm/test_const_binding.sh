#!/usr/bin/env bash
# ============================================================
# test_const_binding.sh -- a name declared with `const` cannot be reassigned,
# on both engines (A246, Bundle 23 PR 2; the owner folded A246 into PR 2 on
# 2026-11-30: `const` binds a name once)
#
# THE DEFECT (observed on a master build, no govern.json)
#
# `const` parsed and bound exactly like `let` (parser.cpp: "is_const currently
# not supported in AST"; docs/language-tour.md: "`const` does not yet prevent
# reassignment"), so `const x = 1  x = 2` printed 2 on both engines. Across
# modules it was worse on the VM: a module's `export const MAX` shares the
# importer's one globals table, so an importer's `MAX = 9` -- or, after `use m`,
# an unqualified `MAX = 9` the importer never imported -- changed the value the
# module's own functions read (the tree-walker gave the importer a copy). And
# `naab-lang fmt` rewrote every `const` as `let`, and every destructuring
# declaration as "/* unknown statement */" (A247).
#
# THE FIX
#
# The binding is constant; what it holds is not frozen (a list or dict a
# constant holds can still change through an index or member store, as in
# JavaScript). One message, include/naab/function_rebind.h.
#   VM compiler: emitSetVariable() refuses an assignment that resolves to a
#     const local or upvalue, or to the file's own `export const`.
#   VM run time: OP_SET_GLOBAL refuses a global recorded as constant at its
#     OP_DEFINE_GLOBAL (CompiledFunction::const_globals), carried into an
#     importer's table and an async VM's copy.
#   Tree-walker: Environment::defineConst(); the assignment refuses it; a
#     same-name named import of a constant is constant; the module loader's
#     export copy keeps the mark.
#   Parser: `const x` with no value is refused (it could never be set).
#   Formatter: writes `const`, and writes destructuring declarations.
#
#   CB-00  CONTROL: const reads, let reassigns, on both engines
#   CB-01  const x = 1 then x = 2: refused, nothing after runs (both engines)
#   CB-02  compound assignment x += 1 refused (both engines)
#   CB-03  assignment from a nested block and from a closure refused (both)
#   CB-04  destructured const names refused, array and dict (both)
#   CB-05  CONTROL: an index and a member store into a constant's list/dict work
#   CB-06  CONTROL: an inner `let` of the name is a new variable: it reassigns,
#          and the outer constant is unchanged
#   CB-07  VM: an assignment in a function never called is refused before the
#          program runs (the tree-walker refuses at run time only: CB-07t is
#          the control that it runs)
#   CB-08  `const x` with no value is a parse error (both)
#   CB-09  a module's own function reassigning its `export const` (both)
#   CB-10  an importer's assignment to an imported constant (both), and an
#          importer's function assigning it (both)
#   CB-11  VM: after `use m`, an unqualified assignment to the module's
#          constant is refused (it used to change the module's value)
#   CB-12  CONTROL: an import alias is the importer's own variable
#   CB-13  `naab-lang fmt` keeps `const` and destructuring, and the formatted
#          program prints what the original printed
#   CB-14  an `async fn` assigning an imported constant (both; on master it
#          changed the async copy only)
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-30 on the default build):
#   C1 emitSetVariable() without the const check   -> CB-01, CB-02, CB-03, CB-03c, CB-04, CB-04d, CB-07
#   C2 VarDeclStmt local not marked is_const         -> CB-01, CB-02, CB-03, CB-03c, CB-07
#   C3 destructured names not marked                 -> CB-04, CB-04d
#   (const_globals_ is GlobalSlot::is_const since A381)
#   C4 OP_SET_GLOBAL without the const_globals_ check -> CB-10, CB-10f, CB-11, CB-14
#   C5 importModule() does not carry const_globals_  -> CB-10, CB-10f, CB-11, CB-14
#   C6 tree-walker assignment without isConstBinding() -> CB-01t, CB-02t, CB-03t, CB-03ct, CB-04t,
#                                                       CB-04dt, CB-09t, CB-10t, CB-10ft, CB-14t
#   C7 the module loader's export copy uses define() -> CB-09t, CB-10t, CB-10ft, CB-14t
#   C8 formatter writes `let` for both               -> CB-13
#   C9 parser accepts `const x` with no value        -> CB-08, CB-08t
#   C10 the async VM is not given const_globals_     -> CB-14
# CB-09 on the VM is held by BOTH checks: no single mutant reds it, C1 and C4
# together do (observed).
# On master (a 62ed81e8 build: 58479874 changed none of the parser, compiler,
# VM, tree-walker or formatter, traced) every subject arm red and the five
# controls green (observed).
# ============================================================
set -uo pipefail
PASS=0; FAIL=0
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_const.XXXXXX")"
trap 'rm -rf "$W"' EXIT
# No govern.json is written; an empty trust store all the same (D8).
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
ok()  { echo "  PASS $1: $2"; PASS=$((PASS+1)); }
bad() { echo "  FAIL $1: $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/      /'; FAIL=$((FAIL+1)); }
echo "=== test_const_binding.sh ==="
[ -x "$NAAB" ] || { echo "UNMEASURABLE: $NAAB not built"; exit 1; }

MSG="is a constant and cannot be reassigned"
# run NAME [flags] -> OUT RC (no govern.json in $W: --no-governance)
run() { local n=$1; shift; OUT=$(cd "$W" && timeout 60 "$NAAB" run "$n.naab" --no-governance "$@" 2>&1); RC=$?; }
got() { [ "$RC" -eq 0 ] && grep -qx "OUT=$1" <<<"$OUT"; }
refused() { [ "$RC" -ne 0 ] && grep -qF "$MSG" <<<"$OUT" && ! grep -q '^AFTER' <<<"$OUT"; }
# both ID NAME DESC: the refusal on the VM (ID) and on the tree-walker (IDt)
both() {
    run "$2"
    if refused; then ok "$1" "VM: $3"; else bad "$1" "VM: not refused (rc=$RC): $3" "$OUT"; fi
    run "$2" --tree-walk
    if refused; then ok "${1}t" "tree-walker: $3"; else bad "${1}t" "tree-walker: not refused (rc=$RC): $3" "$OUT"; fi
}

cat > "$W/base.naab" <<'EOF'
main {
    const x = 1
    let y = 1
    y = 2
    print("OUT=" + string(x) + "," + string(y))
}
EOF
run base; b_vm=$RC; b_out=$OUT; run base --tree-walk
if [ "$b_vm" -eq 0 ] && grep -qx "OUT=1,2" <<<"$b_out" && got "1,2"; then
    ok CB-00 "CONTROL: a constant reads and a let reassigns, on both engines"
else bad CB-00 "the base program did not run (vm rc=$b_vm, tree-walker rc=$RC) -- every arm is UNMEASURABLE" "$b_out
$OUT"; echo "Result: $PASS passed, $FAIL failed"; exit 1; fi

cat > "$W/plain.naab" <<'EOF'
main {
    const x = 1
    print("BEFORE=" + string(x))
    x = 2
    print("AFTER=" + string(x))
}
EOF
both CB-01 plain "const x = 1 then x = 2 is refused and nothing after it runs"

cat > "$W/compound.naab" <<'EOF'
main {
    const n = 1
    n += 1
    print("AFTER=" + string(n))
}
EOF
both CB-02 compound "n += 1 on a constant is refused"

cat > "$W/nested.naab" <<'EOF'
main {
    const x = 1
    if true {
        x = 3
    }
    print("AFTER=" + string(x))
}
EOF
cat > "$W/closure.naab" <<'EOF'
main {
    const x = 1
    let g = fn() { x = 4 }
    g()
    print("AFTER=" + string(x))
}
EOF
both CB-03 nested "an assignment from a nested block is refused"
both CB-03c closure "an assignment from a closure (an upvalue) is refused"

cat > "$W/destr_arr.naab" <<'EOF'
main {
    const [a, b] = [1, 2]
    a = 5
    print("AFTER=" + string(a))
}
EOF
cat > "$W/destr_dict.naab" <<'EOF'
main {
    const {k} = {k: 1}
    k = 5
    print("AFTER=" + string(k))
}
EOF
both CB-04 destr_arr "a name bound by const [a, b] = ... is refused"
both CB-04d destr_dict "a name bound by const {k} = ... is refused"

cat > "$W/contents.naab" <<'EOF'
main {
    const a = [1, 2]
    a[0] = 9
    const d = {k: 1}
    d["k"] = 2
    print("OUT=" + string(a[0]) + "," + string(d["k"]))
}
EOF
run contents; c_vm=$RC; c_out=$OUT; run contents --tree-walk
if [ "$c_vm" -eq 0 ] && grep -qx "OUT=9,2" <<<"$c_out" && got "9,2"; then
    ok CB-05 "CONTROL: an index store into a constant's list and dict works (the binding is constant, not the contents)"
else bad CB-05 "a constant's contents could not change (vm rc=$c_vm, tree-walker rc=$RC)" "$c_out
$OUT"; fi

cat > "$W/shadow.naab" <<'EOF'
main {
    const x = 1
    if true {
        let x = 2
        x = 3
        print("INNER=" + string(x))
    }
    print("OUT=" + string(x))
}
EOF
run shadow; s_vm=$RC; s_out=$OUT; run shadow --tree-walk
if [ "$s_vm" -eq 0 ] && grep -qx "INNER=3" <<<"$s_out" && grep -qx "OUT=1" <<<"$s_out" && got 1 && grep -qx "INNER=3" <<<"$OUT"; then
    ok CB-06 "CONTROL: an inner let of the name is a new variable; the outer constant is unchanged"
else bad CB-06 "shadowing a constant did not work (vm rc=$s_vm, tree-walker rc=$RC)" "$s_out
$OUT"; fi

cat > "$W/uncalled.naab" <<'EOF'
fn never_called() {
    const limit = 3
    limit = 4
}
main {
    print("OUT=ran")
}
EOF
run uncalled
if [ "$RC" -ne 0 ] && grep -qF "$MSG" <<<"$OUT" && ! grep -q '^OUT=' <<<"$OUT"; then
    ok CB-07 "VM: an assignment in a function never called is refused before the program runs"
else bad CB-07 "VM: the uncalled assignment was not refused at compile time (rc=$RC)" "$OUT"; fi
run uncalled --tree-walk
if got ran; then ok CB-07t "CONTROL: the tree-walker refuses at run time only, so the program runs"
else bad CB-07t "tree-walker: the program did not run (rc=$RC)" "$OUT"; fi

cat > "$W/novalue.naab" <<'EOF'
main {
    const x
    print("AFTER=1")
}
EOF
for e in "" "--tree-walk"; do
    run novalue $e
    id="CB-08${e:+t}"
    if [ "$RC" -ne 0 ] && grep -qF "needs a value" <<<"$OUT" && ! grep -q '^AFTER' <<<"$OUT"; then
        ok "$id" "${e:-vm}: const with no value is a parse error"
    else bad "$id" "${e:-vm}: const with no value was accepted (rc=$RC)" "$OUT"; fi
done

# ---- modules ------------------------------------------------------------------------
cat > "$W/m.naab" <<'EOF'
export const MAX = 5
export fn getmax() { return MAX }
EOF
cat > "$W/m2.naab" <<'EOF'
export const LIMIT = 5
export fn bump() { LIMIT = 6 }
export fn getl() { return LIMIT }
EOF
cat > "$W/selfmod.naab" <<'EOF'
import {bump, getl} from "./m2.naab"
main {
    bump()
    print("AFTER=" + string(getl()))
}
EOF
both CB-09 selfmod "a module's own function reassigning its export const is refused"

cat > "$W/importer.naab" <<'EOF'
import {MAX, getmax} from "./m.naab"
main {
    MAX = 9
    print("AFTER=" + string(getmax()))
}
EOF
cat > "$W/importer_fn.naab" <<'EOF'
import {MAX, getmax} from "./m.naab"
fn f() { MAX = 7 }
main {
    f()
    print("AFTER=" + string(getmax()))
}
EOF
both CB-10 importer "an importer's MAX = 9 on an imported constant is refused"
both CB-10f importer_fn "an importer's function assigning an imported constant is refused"

cat > "$W/useplain.naab" <<'EOF'
use m
main {
    MAX = 9
    print("AFTER=" + string(m.getmax()))
}
EOF
run useplain
if refused; then ok CB-11 "VM: after use m, an unqualified MAX = 9 is refused (it changed the module's value)"
else bad CB-11 "VM: an unqualified assignment reached the module's constant (rc=$RC)" "$OUT"; fi

cat > "$W/alias.naab" <<'EOF'
import {MAX as cap, getmax} from "./m.naab"
main {
    cap = 9
    print("OUT=" + string(cap) + "," + string(getmax()))
}
EOF
run alias; a_vm=$RC; a_out=$OUT; run alias --tree-walk
if [ "$a_vm" -eq 0 ] && grep -qx "OUT=9,5" <<<"$a_out" && got "9,5"; then
    ok CB-12 "CONTROL: an import alias is the importer's own variable; the module's constant is unchanged"
else bad CB-12 "an aliased import could not be assigned, or the module saw it (vm rc=$a_vm, tree-walker rc=$RC)" "$a_out
$OUT"; fi

cat > "$W/asy.naab" <<'EOF'
import {MAX, getmax} from "./m.naab"
async fn f() {
    MAX = 7
    return 1
}
main {
    let r = await f()
    print("AFTER=" + string(getmax()))
}
EOF
both CB-14 asy "an async fn assigning an imported constant is refused (on the VM only the run-time check can see it)"

# ---- the formatter -----------------------------------------------------------------
cat > "$W/fmtsrc.naab" <<'EOF'
main {
    const limit = 3
    let [a, b] = [1, 2]
    const {k} = {k: 4}
    let [first, ...rest] = [5, 6, 7]
    print("OUT=" + string(limit + a + b + k + first + len(rest)))
}
EOF
cp "$W/fmtsrc.naab" "$W/fmtout.naab"
run fmtsrc; f_before=$OUT; f_rc=$RC
FOUT=$(cd "$W" && "$NAAB" fmt fmtout.naab 2>&1); FRC=$?
run fmtout
if [ "$f_rc" -eq 0 ] && [ "$FRC" -eq 0 ] && got "$(sed -n 's/^OUT=//p' <<<"$f_before")" \
   && grep -q '^ *const limit = 3' "$W/fmtout.naab" && grep -qF 'const {k}' "$W/fmtout.naab" \
   && grep -qF 'let [first, ...rest]' "$W/fmtout.naab" && ! grep -q 'unknown statement' "$W/fmtout.naab"; then
    ok CB-13 "naab-lang fmt keeps const and destructuring, and the formatted program prints the same"
else bad CB-13 "the formatter lost a const or a declaration (fmt rc=$FRC, run rc=$RC)" "$(cat "$W/fmtout.naab")
$OUT"; fi

echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
