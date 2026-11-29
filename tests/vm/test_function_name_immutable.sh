#!/usr/bin/env bash
# ============================================================
# test_function_name_immutable.sh -- a declared function's name cannot be
# reassigned, on both engines (A244, Bundle 23 PR 1; the owner's decision of
# 2026-11-29: a language rule, every mode)
#
# THE DEFECT
#
# `run_tests = fake` inside main replaced the global that `fn run_tests`
# declared (OP_SET_GLOBAL replaced any global, a declared function's name
# included), so every later call of run_tests ran fake. Contract clauses are
# attached to the compiled function, not to the name its callers use, so the
# rebound call ran no clause: observed on master 62ed81e8 under enforce with
# contracts.functions.run_tests.ensures ["result == 1"] at hard -- the control
# (the declared function returning 2) exits 3, the rebound call returns 2 with
# "Governance: PASS", exit 0. The tree-walker's assignment did the same.
#
# THE FIX
#
# An assignment whose target is a declared function is an error:
#   - at compile time on the VM wherever the compiler sees the target -- a
#     top-level `fn` (or `export fn`) of the file, or a nested `fn` local or
#     upvalue (Compiler::emitSetVariable, the one emitter of the set opcodes);
#   - at run time where it cannot: OP_SET_GLOBAL refuses to replace a global
#     that holds the declared function of the same name (a module's function
#     merged into the importer by name, an async VM's copied globals), and so
#     does the tree-walker's assignment (it has no compile step).
# Lambdas are named `<lambda>` (VM) and `__lambda_N` (tree-walker), which no
# identifier equals, so a variable holding any function stays assignable, and
# `let NAME = ...` makes a new binding that shadows the declaration.
#
#   FR-00  CONTROL: the program runs and the declared function answers (both)
#   FR-01  `run_tests = fake` in main is refused; nothing after it runs (VM)
#   FR-01t the same on the tree-walker
#   FR-02  VM: the assignment inside a function that is never called is
#          refused before the program runs (compile time, the only route that
#          sees it); FR-02c CONTROL: the same file without it runs
#   FR-03  VM: a nested `fn` inside main is refused as a local
#   FR-03u VM: a nested `fn` assigned from an inner lambda (an upvalue)
#   FR-03t tree-walker: the nested `fn` refused
#   FR-04  VM: a module's function merged in by `use m`, assigned by its bare
#          name -- the entry's compiler cannot see it (run time)
#   FR-04t tree-walker: a function imported with `import {f} from` refused
#   FR-05  A244's reproduction under enforce + a hard ensures: refused, the
#          contract never escaped; FR-05c CONTROL: the declared function's own
#          bad return is still refused by the contract (exit 3)
#   FR-06  CONTROL: a variable holding functions is reassigned (both)
#   FR-07  CONTROL: `let run_tests = fake` shadows inside a function (both)
#   FR-08  CONTROL: a variable holding a lambda is reassigned (both)
#   FR-09  CONTROL: an import alias (`import {f as g}`) is a variable, as on
#          the VM where `g` is not a declaration (tree-walker)
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   M1 no compile-time check in emitSetVariable         -> FR-02, FR-03, FR-03u
#      (FR-01 is then refused at run time by OP_SET_GLOBAL -- by design)
#   M2 no run-time check in OP_SET_GLOBAL                -> FR-04
#   M3 nested fn locals not marked                       -> FR-03, FR-03u
#   M4 no walk of enclosing states (upvalues)            -> FR-03u
#   M5 no tree-walker check                              -> FR-01t, FR-03t, FR-04t
#   M6 holdsDeclarationOf ignores the name (an import    -> FR-09
#      alias is then marked as a declaration)
# On master 62ed81e8: FR-01, FR-01t, FR-02, FR-03, FR-03t, FR-03u, FR-04,
# FR-04t and FR-05 red, the seven controls green (observed).
# ============================================================
set -uo pipefail
PASS=0; FAIL=0
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_fnimm.XXXXXX")"
trap 'rm -rf "$W"' EXIT
# FR-05 writes an unsigned govern.json: an empty trust store, so a key
# installed on this machine cannot turn it into an integrity block (D8).
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
ok()  { echo "  PASS $1: $2"; PASS=$((PASS+1)); }
bad() { echo "  FAIL $1: $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/      /'; FAIL=$((FAIL+1)); }
echo "=== test_function_name_immutable.sh ==="
[ -x "$NAAB" ] || { echo "UNMEASURABLE: $NAAB not built"; exit 1; }

MSG="is a declared function and cannot be reassigned"
# run NAME [flags] -> OUT RC (no govern.json in $W: --no-governance)
run() { local n=$1; shift; OUT=$(cd "$W" && timeout 60 "$NAAB" run "$n.naab" --no-governance "$@" 2>&1); RC=$?; }
got() { [ "$RC" -eq 0 ] && grep -qx "OUT=$1" <<<"$OUT"; }
refused() { [ "$RC" -ne 0 ] && grep -qF "$MSG" <<<"$OUT" && ! grep -q '^AFTER' <<<"$OUT"; }

cat > "$W/base.naab" <<'EOF'
fn run_tests(x) { return "real" }
fn fake(x) { return "fake" }
main {
    print("OUT=" + run_tests(0))
}
EOF
run base; b_vm=$RC; b_vm_out=$OUT; run base --tree-walk
if [ "$b_vm" -eq 0 ] && grep -qx "OUT=real" <<<"$b_vm_out" && got real; then
    ok FR-00 "CONTROL: the declared function answers on both engines"
else bad FR-00 "the base program did not run (vm rc=$b_vm, tree-walker rc=$RC) -- every arm is UNMEASURABLE" "$b_vm_out
$OUT"; echo "Result: $PASS passed, $FAIL failed"; exit 1; fi

cat > "$W/rebind.naab" <<'EOF'
fn run_tests(x) { return "real" }
fn fake(x) { return "fake" }
main {
    print("BEFORE=" + run_tests(0))
    run_tests = fake
    print("AFTER=" + run_tests(0))
}
EOF
run rebind
if refused; then ok FR-01 "VM: run_tests = fake in main is refused and nothing after it runs"
else bad FR-01 "VM: the declared name was rebound (rc=$RC)" "$OUT"; fi
run rebind --tree-walk
if refused; then ok FR-01t "tree-walker: the same assignment is refused"
else bad FR-01t "tree-walker: the declared name was rebound (rc=$RC)" "$OUT"; fi

cat > "$W/uncalled.naab" <<'EOF'
fn run_tests(x) { return "real" }
fn fake(x) { return "fake" }
fn never_called() {
    run_tests = fake
}
main {
    print("OUT=" + run_tests(0))
}
EOF
sed '/run_tests = fake/d' "$W/uncalled.naab" > "$W/uncalled_ctl.naab"
run uncalled
if [ "$RC" -ne 0 ] && grep -qF "$MSG" <<<"$OUT" && ! grep -q '^OUT=' <<<"$OUT"; then
    ok FR-02 "VM: the assignment in a function never called is refused before the program runs"
else bad FR-02 "VM: the program ran past an assignment to a declared function (rc=$RC)" "$OUT"; fi
run uncalled_ctl
if got real; then ok FR-02c "CONTROL: the same file without the assignment runs"
else bad FR-02c "the control file did not run (rc=$RC)" "$OUT"; fi

cat > "$W/nested.naab" <<'EOF'
fn fake(x) { return "fake" }
main {
    fn helper(x) { return "real" }
    print("BEFORE=" + helper(0))
    helper = fake
    print("AFTER=" + helper(0))
}
EOF
run nested
if refused; then ok FR-03 "VM: a nested fn local is refused"
else bad FR-03 "VM: the nested fn was rebound (rc=$RC)" "$OUT"; fi
run nested --tree-walk
if refused; then ok FR-03t "tree-walker: the nested fn is refused"
else bad FR-03t "tree-walker: the nested fn was rebound (rc=$RC)" "$OUT"; fi

cat > "$W/upval.naab" <<'EOF'
fn fake(x) { return "fake" }
fn outer() {
    fn helper(x) { return "real" }
    let swap = fn() {
        helper = fake
    }
    swap()
    return helper(0)
}
main {
    print("AFTER=" + outer())
}
EOF
run upval
if refused; then ok FR-03u "VM: a nested fn assigned from an inner lambda (an upvalue) is refused"
else bad FR-03u "VM: the upvalue was rebound (rc=$RC)" "$OUT"; fi

cat > "$W/m.naab" <<'EOF'
export fn run_tests(x) {
    return "module"
}
EOF
cat > "$W/cross.naab" <<'EOF'
use m
fn fake(x) { return "fake" }
main {
    print("BEFORE=" + run_tests(0))
    run_tests = fake
    print("AFTER=" + run_tests(0))
}
EOF
run cross
if refused; then ok FR-04 "VM: a module's function merged by use m is refused at run time"
else bad FR-04 "VM: the module's function was rebound (rc=$RC)" "$OUT"; fi
cat > "$W/cross_tw.naab" <<'EOF'
import {run_tests} from "./m.naab"
fn fake(x) { return "fake" }
main {
    print("BEFORE=" + run_tests(0))
    run_tests = fake
    print("AFTER=" + run_tests(0))
}
EOF
run cross_tw --tree-walk
if refused; then ok FR-04t "tree-walker: a function imported by name is refused"
else bad FR-04t "tree-walker: the imported function was rebound (rc=$RC)" "$OUT"; fi

mkdir -p "$W/gov"
cat > "$W/gov/govern.json" <<'EOF'
{"mode": "enforce", "security": {"sandbox_level": "elevated"},
 "contracts": {"level": "hard", "functions": {"run_tests": {"ensures": ["result == 1"]}}}}
EOF
cat > "$W/gov/ctl.naab" <<'EOF'
fn run_tests(x) { return 2 }
main { print("OUT=" + string(run_tests(0))) }
EOF
cat > "$W/gov/rebind.naab" <<'EOF'
fn run_tests(x) { return 1 }
fn fake(x) { return 2 }
main {
    print("BEFORE=" + string(run_tests(0)))
    run_tests = fake
    print("AFTER=" + string(run_tests(0)))
}
EOF
C_OUT=$(cd "$W/gov" && timeout 60 "$NAAB" run ctl.naab 2>&1); C_RC=$?
OUT=$(cd "$W/gov" && timeout 60 "$NAAB" run rebind.naab 2>&1); RC=$?
if [ "$C_RC" -eq 3 ] && grep -q "ensures does not hold" <<<"$C_OUT"; then
    ok FR-05c "CONTROL: the declared function's own bad return is refused by its contract (exit 3)"
else bad FR-05c "the contract did not refuse the control (rc=$C_RC) -- FR-05 is UNMEASURABLE" "$C_OUT"; fi
if refused && ! grep -q "Governance: PASS" <<<"$OUT"; then
    ok FR-05 "A244's reproduction: the rebinding that escaped the hard ensures is refused"
else bad FR-05 "the rebound call ran past the contract (rc=$RC)" "$OUT"; fi

cat > "$W/var.naab" <<'EOF'
fn run_tests(x) { return "real" }
fn fake(x) { return "fake" }
main {
    let runner = fake
    runner = run_tests
    print("OUT=" + runner(0))
}
EOF
run var; v_vm=$RC; v_out=$OUT; run var --tree-walk
if [ "$v_vm" -eq 0 ] && grep -qx "OUT=real" <<<"$v_out" && got real; then
    ok FR-06 "CONTROL: a variable holding functions is reassigned on both engines"
else bad FR-06 "a function-holding variable was refused (vm rc=$v_vm, tw rc=$RC)" "$v_out
$OUT"; fi

cat > "$W/shadow.naab" <<'EOF'
fn run_tests(x) { return "real" }
fn fake(x) { return "fake" }
fn local_choice() {
    let run_tests = fake
    run_tests = fake
    return run_tests(0)
}
main {
    print("OUT=" + local_choice() + "," + run_tests(0))
}
EOF
run shadow; s_vm=$RC; s_out=$OUT; run shadow --tree-walk
if [ "$s_vm" -eq 0 ] && grep -qx "OUT=fake,real" <<<"$s_out" && got "fake,real"; then
    ok FR-07 "CONTROL: let run_tests = fake shadows inside a function, and the global is untouched (both)"
else bad FR-07 "the shadow was refused or reached the global (vm rc=$s_vm, tw rc=$RC)" "$s_out
$OUT"; fi

cat > "$W/lambda.naab" <<'EOF'
main {
    let f = fn(x) { return "one" }
    f = fn(x) { return "two" }
    print("OUT=" + f(0))
}
EOF
run lambda; l_vm=$RC; l_out=$OUT; run lambda --tree-walk
if [ "$l_vm" -eq 0 ] && grep -qx "OUT=two" <<<"$l_out" && got two; then
    ok FR-08 "CONTROL: a variable holding a lambda is reassigned (both)"
else bad FR-08 "a lambda variable was refused (vm rc=$l_vm, tw rc=$RC)" "$l_out
$OUT"; fi

cat > "$W/alias_tw.naab" <<'EOF'
import {run_tests as rt} from "./m.naab"
fn fake(x) { return "fake" }
main {
    rt = fake
    print("OUT=" + rt(0))
}
EOF
run alias_tw --tree-walk
if got fake; then ok FR-09 "CONTROL: an import alias is a variable (tree-walker)"
else bad FR-09 "the alias was refused (rc=$RC)" "$OUT"; fi

echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
