#!/usr/bin/env bash
# A310: a declared type is checked on the VM as on the tree-walker.
#
# The VM, the engine every enforced run uses, never checked a declared type:
# its function record had a slot for the parameter types that the compiler
# never filled, so `fn f(x: int)` took a string, `fn g() -> int` returned one,
# `let x: int = "s"` held one and a struct literal's field took any value.
# tests/robustness/test_type_enforcement.naab printed "23/41" under exit 0 on
# master. One rule now serves both engines (include/naab/declared_type.h).
#
# Each case runs on the VM and on the tree-walker (no govern.json is found,
# so --tree-walk is allowed) and both must give the case's expected result:
# ERR:<text> (a catchable error naming it) or OK:<value>. Cases the engines
# are known to answer differently (A311, the tree-walker's own gaps) run on
# the VM only and say so.
#
#   DT-00  control: a well-typed program runs on both engines
#   DT-01  a parameter refuses the wrong type (direct call)
#   DT-02  a return value of the wrong type is refused
#   DT-03  `let x: T` refuses the wrong type
#   DT-04  a struct literal's field refuses the wrong type
#   DT-05  null to a non-nullable parameter: a null-safety error
#   DT-05c control: a nullable parameter admits null
#   DT-06  a union refuses a type outside it
#   DT-07  a struct-typed parameter admits an instance and refuses an int
#   DT-08  an enum-typed parameter admits the enum's value
#   DT-09  a callback (sorted) is checked: a comparator typed int given strings
#   DT-10  a generic parameter T admits anything (the tree-walker used to read
#          "expects unknown" and refuse it on a callback)
#   DT-11  a dict parameter refuses a struct instance (the VM's instance is a dict)
#   DT-12  an int is not a float (the tree-walker's rule, kept)
#   DT-13  control: an untyped parameter admits null
#   DT-14  VM: falling off the end of `-> int` returns null and is refused
#   DT-15  VM: an async fn's argument is refused at the call
#   DT-16  VM: a generator's argument is refused when the generator is made
#   DT-17  a lambda's parameter is checked
#   DT-18  a function-typed parameter admits a named function and a lambda (the
#          VM's closure, which getTypeName() calls "unknown") and refuses an int
#
# Kill table (each mutant turns the named arm red; revert-checked):
#   K1  VM::callFunction() checks no argument                 -> DT-01, DT-09, DT-17
#   K2  OP_RETURN checks no return type                       -> DT-02
#   K3  OP_RETURN_NULL checks no return type                  -> DT-14
#   K4  the compiler emits no check for `let x: T`            -> DT-03
#   K5  the compiler emits no check for a struct field        -> DT-04
#   K6  a VM struct instance (a dict) is not read as a struct -> DT-07
#   K7  an enum value is not admitted as its enum             -> DT-08
#   K8  a type parameter admits nothing (its match and paramTypeError()'s
#       early return both broken; either alone is equivalent)     -> DT-10
#   K9  a dict parameter admits a struct instance             -> DT-11
#   K10 the async call path checks no argument                -> DT-15
#   K11 the generator path checks no argument                 -> DT-16
#   K12 a VM closure is not admitted as a function            -> DT-18
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$REPO/build/naab-lang}}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }

T="$(mktemp -d "${TMPDIR:-/tmp}/naab_dtypes_XXXXXX")"
trap 'rm -rf "$T"' EXIT
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }

# run ENGINE PROGRAM -> OUT (each program prints R=<result> exactly once)
run() {
    printf '%s\n' "$2" > "$T/p.naab"
    if [ "$1" = vm ]; then OUT="$(cd "$T" && timeout 60 "$NAAB" --no-governance p.naab 2>&1)"
    else OUT="$(cd "$T" && timeout 60 "$NAAB" --no-governance --tree-walk p.naab 2>&1)"; fi
}
# check ID ENGINES EXPECT PROGRAM -- EXPECT is ERR:<text> or OK:<value>
check() {
    local id="$1" engines="$2" expect="$3" prog="$4" e bad=""
    for e in $engines; do
        run "$e" "$prog"
        local line; line="$(grep -m1 '^R=' <<<"$OUT")"
        case "$expect" in
            ERR:*) grep -q "^R=ERR:.*${expect#ERR:}" <<<"$line" || bad="$bad $e:[${line:-$(tail -1 <<<"$OUT")}]" ;;
            OK:*)  [ "$line" = "R=${expect#OK:}" ] || bad="$bad $e:[${line:-$(tail -1 <<<"$OUT")}]" ;;
        esac
    done
    if [ -z "$bad" ]; then pass "$id" "$5"; else fail "$id" "$5" "$bad"; fi
}
# wrap BODY -> a program that prints R=OK:<value> or R=ERR:<message>
wrap() {
    printf '%s\nmain {\n    try {\n        let v = %s\n        print("R=" + string(v))\n    } catch (e) {\n        print("R=ERR:" + string(e["message"]))\n    }\n}\n' "$1" "$2"
}

echo "=== declared types on the VM and the tree-walker (A310) ==="
BOTH="vm tw"
check DT-00 "$BOTH" OK:7 "$(wrap 'fn f(x: int) -> int { return x + 2 }' 'f(5)')" "CONTROL: a well-typed call runs"
check DT-01 "$BOTH" "ERR:Parameter 'x' of function 'f' expects int, but got string" \
    "$(wrap 'fn f(x: int) -> int { return 1 }' 'f("s")')" "a parameter refuses the wrong type"
check DT-02 "$BOTH" "ERR:Function 'g' expects return type int, but got string" \
    "$(wrap 'fn g() -> int { return "s" }' 'g()')" "a return value of the wrong type is refused"
check DT-03 "$BOTH" "ERR:Variable 'n' expects int, but got string" \
    "$(wrap 'fn h() -> int {
    let n: int = "s"
    return 1
}' 'h()')" "let x: T refuses the wrong type"
check DT-04 "$BOTH" "ERR:Field 'x' of struct 'Point' expects int, but got string" \
    "$(wrap 'struct Point { x: int }
fn mk() -> int {
    let p = Point { x: "s" }
    return 1
}' 'mk()')" "a struct literal field refuses the wrong type"
check DT-05 "$BOTH" "ERR:Null safety error: Cannot pass null to non-nullable parameter 'x'" \
    "$(wrap 'fn f(x: int) -> int { return 1 }' 'f(null)')" "null to a non-nullable parameter"
check DT-05c "$BOTH" OK:null "$(wrap 'fn f(x: int?) -> int? { return x }' 'f(null)')" "CONTROL: a nullable parameter admits null"
check DT-06 "$BOTH" "ERR:expects int | string, but got float" \
    "$(wrap 'fn u(x: int | string) -> int { return 1 }' 'u(2.5)')" "a union refuses a type outside it"
# DT-07 has two halves: an instance is admitted, an int is not
s_ok=1; bad=""
for e in $BOTH; do
    run "$e" "$(wrap 'struct Point { y: string }
fn takes(q: Point) -> string { return q.y }' 'takes(Point { y: "a" })')"
    grep -q '^R=a$' <<<"$OUT" || { s_ok=0; bad="$bad $e(instance):[$(grep -m1 '^R=' <<<"$OUT")]"; }
    run "$e" "$(wrap 'struct Point { y: string }
fn takes(q: Point) -> string { return q.y }' 'takes(5)')"
    grep -q "^R=ERR:.*expects Point, but got int" <<<"$OUT" || { s_ok=0; bad="$bad $e(int):[$(grep -m1 '^R=' <<<"$OUT")]"; }
done
if [ $s_ok = 1 ]; then pass DT-07 "a struct parameter admits an instance and refuses an int"
else fail DT-07 "a struct parameter admits an instance and refuses an int" "$bad"; fi
check DT-08 "$BOTH" OK:1 "$(wrap 'enum Color { Red, Green }
fn takec(k: Color) -> int { return 1 }' 'takec(Color.Green)')" "an enum parameter admits its value"
check DT-09 "$BOTH" "ERR:Parameter 'a' of function 'byv' expects int, but got string" \
    "$(wrap 'fn byv(a: int, b: int) -> int { return a - b }' '["b", "a"].sorted(byv)')" "a typed comparator given strings is refused"
check DT-10 "$BOTH" "OK:[1, 3]" "$(wrap 'fn first<T>(a: T, b: T) -> int { return a - b }' '[3, 1].sorted(first)')" \
    "a generic parameter admits anything, on a callback too"
check DT-11 "$BOTH" "ERR:expects dict, but got struct" \
    "$(wrap 'struct Point { y: string }
fn d(x: dict) -> int { return 1 }' 'd(Point { y: "a" })')" "a dict parameter refuses a struct instance"
check DT-12 "$BOTH" "ERR:expects float, but got int" "$(wrap 'fn g(x: float) -> float { return x }' 'g(2)')" "an int is not a float"
check DT-13 "$BOTH" OK:null "$(wrap 'fn f(x) { return x }' 'f(null)')" "CONTROL: an untyped parameter admits null"
check DT-14 vm "ERR:Cannot return null from function 'falls' with non-nullable return type int" \
    "$(wrap 'fn falls(x: int) -> int { if x > 0 { return x } }' 'falls(-1)')" "VM: falling off the end of -> int is refused (the tree-walker returns its last value, A311)"
check DT-15 vm "ERR:Parameter 'x' of function 'aplus' expects int, but got string" \
    "$(wrap 'async fn aplus(x: int) -> int { return x + 1 }' 'aplus("s")')" "VM: an async fn's argument is refused at the call"
check DT-16 vm "ERR:Parameter 'n' of function 'gen' expects int, but got string" \
    "$(wrap 'fn gen(n: int) { yield n }' 'gen("s")')" "VM: a generator's argument is refused when it is made (the tree-walker's direct call does not check it, A311)"
check DT-17 "$BOTH" "ERR:expects int, but got string" \
    "$(wrap 'fn apply(f, v) { return f(v) }' 'apply(fn(x: int) { return x }, "s")')" "a lambda's parameter is checked"

f_ok=1; bad=""
for e in $BOTH; do
    run "$e" "$(wrap 'fn apply(f: function, v) { return f(v) }
fn twice(x) { return x * 2 }' 'string(apply(twice, 3)) + "," + string(apply(fn(x) { return x + 1 }, 3))')"
    grep -q '^R=6,4$' <<<"$OUT" || { f_ok=0; bad="$bad $e(fn):[$(grep -m1 '^R=' <<<"$OUT")]"; }
    run "$e" "$(wrap 'fn apply(f: function, v) { return f(v) }' 'apply(5, 3)')"
    grep -q "^R=ERR:.*expects function, but got int" <<<"$OUT" || { f_ok=0; bad="$bad $e(int):[$(grep -m1 '^R=' <<<"$OUT")]"; }
done
if [ $f_ok = 1 ]; then pass DT-18 "a function parameter admits a named function and a lambda, and refuses an int"
else fail DT-18 "a function parameter admits a named function and a lambda, and refuses an int" "$bad"; fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
