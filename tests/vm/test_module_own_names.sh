#!/usr/bin/env bash
# test_module_own_names.sh -- each file's code means the names of its own file
# (A381).
#
# The VM kept every top-level name of a program and of the modules it imports in
# one table. When two files used one name, whichever was imported last won for
# both: `import {check} from "./good.naab"` then `import {helper} from
# "./other.naab"` ran other's check, with exit 0 and no message; two modules
# that each kept a `count` counted in one variable; a program with a function
# named `len` replaced `len` inside the modules it imports. The tree-walker,
# which keeps a table per file, was right in all of them. Now the VM does too
# (GlobalSlot in include/naab/vm.h): a module and whoever imports it share the
# variable, and two modules never do.
#
# Every ON-arm runs on both engines and must give the same, spelled-out result.
#
#   ON-00  CONTROL: two modules with no name in common.
#   ON-01  the program runs the function it imported, not the one a later
#          import brings along; ON-01b the other order; ON-01c from inside a
#          function and a lambda of the program.
#   ON-02  `import {f as g}` beside `import {f}`: each is its own.
#   ON-03  a name imported from one module, declared as a VARIABLE by another.
#   ON-04  two modules' variables of one name: each module reads and changes its
#          own, and the program reads the one it imported.
#   ON-05  the same for a list and a dict that are changed in place.
#   ON-06  a module that imports two modules itself: its code means what it
#          imported.
#   ON-07  a module's private function beside the program's own of that name.
#   ON-08  `use a as b_name` keeps its module when a later one declares b_name.
#   ON-09  importing one name twice: the last import wins, as it always did.
#   ON-10  `import {f as v}` is f, though the module has a v of its own.
# On the VM only:
#   OV-01  an async fn of the program and one of a module, each with its file's
#          names; what they change stays in the async call, as before.
#   OV-02  unchanged: a variable imported by name is the module's own, so the
#          program sees the module change it, and a cached second import does
#          not reset it.
#   OV-03  a constant of one module does not freeze another's variable of that
#          name; OV-03c CONTROL: assigning the imported constant is refused.
#   OV-04  a value only a module's functions can reach survives the collector.
#   OV-05  a function of a contract (must_produce) is the one the program
#          imported; OV-05c CONTROL: importing the other one is refused.
#   OV-06  taint follows the variable, not its name: a clean value written to
#          another module's variable does not clean the program's tainted one;
#          OV-06b a tainted one there does not taint the program's clean one;
#          OV-06c CONTROL: the clean case prints when nothing is tainted.
#   OV-06d a tainted value written to a module's variable is tainted when that
#          module hands it back; OV-06e an async fn's copy of a tainted variable
#          is tainted.
#   OV-07  the program's own `len` and `string` do not reach a module's code (on
#          the tree-walker they still do: a built-in's name is looked up in the
#          program first there).
#   OV-08  async fns that replace a module's variables 17 million times do not
#          use up the value handles, of which a run has 16.7 million (takes about
#          15 s on an unoptimised build).
#   OV-09  a finished async fn nobody has awaited yet keeps its result while the
#          collector runs, and its copies are not taken for garbage.
#
# RED on master 3581b7b3: ON-01, ON-01c, ON-02 to ON-06, ON-08, ON-10, OV-01,
# OV-03 to OV-07 (OV-06c too: the program printed b's variable for its own).
#
# Kill table (mutants of src/vm/vm.cpp, by hand, each a build of its own):
#   an import replaces names the file bound itself   ON-01 to ON-04, ON-06, ON-08, OV-01, OV-03, OV-05, OV-06
#   every frame reads the program's table            ON-01, ON-01b, ON-03 to ON-07, OV-01, OV-03, OV-04, OV-06, OV-07
#   a definition writes into the slot it finds       ON-07
#   a named import copies the value                  OV-02, OV-03c
#   an async fn's copied function loses its file     OV-01
#   the async VM has no module tables                OV-01
#   ... or the caller's own                          OV-01
#   a constant's slot is not asked                   OV-03c
#   ... or not copied for an async fn                test_const_binding.sh CB-14
#   the collector does not see module tables         OV-04
#   taint is read by name                            OV-06, OV-06b
#   an assignment leaves the slot's taint            OV-06d
#   an async fn's copy drops the taint               OV-06e
#   a module's own imports' tables are lost          ON-06
#   an aliased import takes the module's own name    ON-10
#   each import copies the module's variables        OV-02
#   an async fn frees the values it replaces itself  OV-08
#   ... or its copies stay shared after it ends      OV-09
set -uo pipefail
PASS=0; FAIL=0
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_ownnames.XXXXXX")"
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
trap 'rm -rf "$W"' EXIT
ok()  { echo "  PASS $1: $2"; PASS=$((PASS+1)); }
bad() { echo "  FAIL $1: $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/      /'; FAIL=$((FAIL+1)); }
[ -x "$NAAB" ] || { echo "UNMEASURABLE: $NAAB not built"; exit 1; }

echo "=== each file's own names (A381) ==="
cat > "$W/a.naab" <<'EOF'
export let v = "a.v"
export let count = 0
export let box = ["a"]
export let state = {"who": "a"}
export fn f() { return "a.f" }
export fn a_f() { return f() }
export fn a_v() { return v }
export fn a_inc() { count = count + 1
    return count }
export fn a_box() { return len(box) }
export fn a_who() { return state.get("who") }
export fn a_len(x) { return len(x) }
export fn a_text(x) { return string(x) + "!" }
fn a_private() { return "a.private" }
export fn a_priv() { return a_private() }
EOF
cat > "$W/b.naab" <<'EOF'
export let v = "b.v"
export let count = 0
export let box = ["b", "b"]
export let state = {"who": "b"}
export let g_var = "b's own"
export fn f() { return "b.f" }
export fn b_f() { return f() }
export fn b_v() { return v }
export fn b_set(x) { v = x
    return v }
export fn b_inc() { count = count + 1
    return count }
export fn b_box() { box.push("more")
    return len(box) }
export fn b_who(w) { state["who"] = w
    return state.get("who") }
EOF
cat > "$W/plain.naab" <<'EOF'
export fn plain() { return "plain" }
EOF
cat > "$W/fvar.naab" <<'EOF'
export let f = "a text"
export fn fv() { return f }
EOF
cat > "$W/mid.naab" <<'EOF'
import {f, v, a_who} from "./a.naab"
import {b_f, b_v} from "./b.naab"
export fn mid() { return f() + " " + v + " " + a_who() + " " + b_f() + " " + b_v() }
EOF

# both ID NAME WANT MESSAGE < program: the same lines on both engines
both() {
    local id=$1 want=$2 msg=$3 vm tw rv rt
    cat > "$W/$id.naab"
    vm=$(cd "$W" && timeout 60 "$NAAB" run "$id.naab" --no-governance 2>"$W/err"); rv=$?
    tw=$(cd "$W" && timeout 60 "$NAAB" --tree-walk --no-governance "$id.naab" 2>/dev/null); rt=$?
    vm=$(tr '\r\n' ' |' <<<"$vm"); tw=$(tr '\r\n' ' |' <<<"$tw")
    vm=${vm// |/|}; tw=${tw// |/|}
    if [ "$rv" -eq 0 ] && [ "$rt" -eq 0 ] && [ "$vm" = "$want|" ] && [ "$tw" = "$want|" ]; then ok "$id" "$msg"
    else bad "$id" "$msg" "want $want|
VM   rc=$rv $vm
tree rc=$rt $tw"; fi
}

both ON-00 "a.f|plain" "CONTROL: two modules with no name in common" <<'EOF'
import {f} from "./a.naab"
import {plain} from "./plain.naab"
main { print(f()); print(plain()) }
EOF
both ON-01 "a.f|b.f" "the program runs the function it imported, not a later module's" <<'EOF'
import {f} from "./a.naab"
import {b_f} from "./b.naab"
main { print(f()); print(b_f()) }
EOF
both ON-01b "a.f|b.f" "the same in the other order" <<'EOF'
import {b_f} from "./b.naab"
import {f} from "./a.naab"
main { print(f()); print(b_f()) }
EOF
both ON-01c "a.f|a.f" "the same from inside the program's function and lambda" <<'EOF'
import {f} from "./a.naab"
import {b_f} from "./b.naab"
fn inner() { return f() }
main { let l = fn() { return f() }
    print(inner()); print(l()) }
EOF
both ON-02 "a.f|b.f" "import {f as g} beside import {f}: each is its own" <<'EOF'
import {f} from "./a.naab"
import {f as g} from "./b.naab"
main { print(f()); print(g()) }
EOF
both ON-03 "a.f|a text" "a function of one module, a variable of that name in another" <<'EOF'
import {f} from "./a.naab"
import {fv} from "./fvar.naab"
main { print(f()); print(fv()) }
EOF
both ON-04 "a.v|a.v|b.v|new|a.v|1|2|1|3" "each module has its own variable, and the program the one it imported" <<'EOF'
import {v, a_v, a_inc} from "./a.naab"
import {b_v, b_set, b_inc} from "./b.naab"
main { print(v); print(a_v()); print(b_v()); print(b_set("new")); print(a_v())
    print(a_inc()); print(a_inc()); print(b_inc()); print(a_inc()) }
EOF
both ON-05 "3|1|changed|a" "a list and a dict changed in place change in their own module" <<'EOF'
import {a_box, a_who} from "./a.naab"
import {b_box, b_who} from "./b.naab"
main { print(b_box()); print(a_box()); print(b_who("changed")); print(a_who()) }
EOF
both ON-06 "a.f a.v a b.f b.v|new|a.f a.v a b.f new" "a module that imports two modules means what it imported" <<'EOF'
import {mid} from "./mid.naab"
import {b_set} from "./b.naab"
main { print(mid()); print(b_set("new")); print(mid()) }
EOF
both ON-07 "a.private|the program's" "a module's private function beside the program's own of that name" <<'EOF'
import {a_priv} from "./a.naab"
fn a_private() { return "the program's" }
main { print(a_priv()); print(a_private()) }
EOF
both ON-08 "a.f|b's own" "use a as g_var keeps its module when b declares g_var" <<'EOF'
use a as g_var
use b as z
main { print(g_var.f()); print(z.g_var) }
EOF
both ON-09 "b.f" "importing one name twice: the last import wins" <<'EOF'
import {f} from "./a.naab"
import {f} from "./b.naab"
main { print(f()) }
EOF
both ON-10 "a.f|a.v" "import {f as v} is f, though the module has a v of its own" <<'EOF'
import {f as v, a_v} from "./a.naab"
main { print(v()); print(a_v()) }
EOF

# vm ID [flags] < program -> OUT (stdout lines joined with |), ERR, RC
vm() {
    local id=$1; shift
    cat > "$W/$id.naab"
    OUT=$(cd "$W" && timeout 60 "$NAAB" run "$id.naab" --no-governance "$@" 2>"$W/err"); RC=$?
    OUT=$(tr '\r\n' ' |' <<<"$OUT"); OUT=${OUT// |/|}
}
is() { if [ "$RC" -eq 0 ] && [ "$OUT" = "$2|" ]; then ok "$1" "$3"; else bad "$1" "$3" "want $2|
rc=$RC $OUT
$(head -3 "$W/err")"; fi; }

cat > "$W/amod.naab" <<'EOF'
export let v = "amod.v"
async fn work() { v = v + "+"
    return v }
export fn run_work() { return await work() }
export fn amod_v() { return v }
EOF
vm OV-01 <<'EOF'
import {f, v} from "./a.naab"
import {run_work, amod_v} from "./amod.naab"
import {b_f} from "./b.naab"
async fn mine() { return f() + " " + v }
main { print(await mine()); print(run_work()); print(amod_v()); print(v) }
EOF
is OV-01 "a.f a.v|amod.v+|amod.v|a.v" "async fns of the program and of a module use their own file's names"

cat > "$W/again.naab" <<'EOF'
import {a_inc} from "./a.naab"
export fn again() { return a_inc() }
EOF
vm OV-02 <<'EOF'
import {count, a_inc} from "./a.naab"
import {again} from "./again.naab"
main { a_inc(); print(count); print(again()); print(count) }
EOF
is OV-02 "1|2|2" "unchanged: an imported variable is the module's own, in every file that imports it"

cat > "$W/k1.naab" <<'EOF'
export const MAX = 1
export fn k1_max() { return MAX }
EOF
cat > "$W/k2.naab" <<'EOF'
export let MAX = 2
export fn k2_set(x) { MAX = x
    return MAX }
EOF
vm OV-03 <<'EOF'
import {MAX, k1_max} from "./k1.naab"
import {k2_set} from "./k2.naab"
main { print(k2_set(7)); print(MAX); print(k1_max()) }
EOF
is OV-03 "7|1|1" "one module's constant does not freeze another's variable of that name"
vm OV-03c <<'EOF'
import {MAX} from "./k1.naab"
fn change() { MAX = 9 }
main { change(); print("changed " + string(MAX)) }
EOF
if [ "$RC" -ne 0 ] && ! grep -q "changed" <<<"$OUT" && grep -qi "constant" <<<"$OUT$(cat "$W/err")"; then
    ok OV-03c "CONTROL: assigning the imported constant is refused"
else bad OV-03c "the imported constant was assigned (rc=$RC)" "$OUT"; fi

cat > "$W/g1.naab" <<'EOF'
export let items = [[1], [2], [3]]
export fn g1_sum() { let n = 0
    for i in items { n = n + i[0] }
    return n }
EOF
cat > "$W/g2.naab" <<'EOF'
export let items = [["x"]]
export fn g2_len() { return len(items) }
EOF
vm OV-04 --gc-threshold 200 --gc-stats <<'EOF'
import {g1_sum} from "./g1.naab"
import {g2_len, items} from "./g2.naab"
main {
    let i = 0
    let keep = []
    while i < 3000 { keep = [[i], [i, i]]
        i = i + 1 }
    print(g1_sum()); print(g2_len()); print(len(items))
}
EOF
if ! grep -qE "Collections run: [1-9]" <<<"$OUT$(cat "$W/err")"; then
    bad OV-04 "UNMEASURABLE: the collector did not run" "$OUT $(cat "$W/err")"
elif grep -q "6|1|1|" <<<"$OUT"; then ok OV-04 "a value only a module's functions can reach survives the collector"
else bad OV-04 "a module's value was lost (rc=$RC)" "$OUT"; fi

vm OV-07 <<'EOF'
import {a_len, a_text} from "./a.naab"
fn len(x) { return "mine" }
fn string(x) { return "mine" }
main { print(a_len("abc")); print(a_text(5)); print(len("abc")) }
EOF
is OV-07 "3|5!|mine" "the program's own len and string do not reach a module's code"

# A first version of the table per file freed a replaced value on the async fn's
# own thread, where its handle is never used again.
{ i=0; while [ $i -lt 3000 ]; do echo "export let v$i = \"s\""; i=$((i+1)); done
  echo "export fn put(x) {"; i=0; while [ $i -lt 3000 ]; do echo "    v$i = x"; i=$((i+1)); done
  echo "    return 1"; echo "}"; } > "$W/many.naab"
vm OV-08 --timeout 60 <<'EOF'
import {put} from "./many.naab"
async fn w(i) { return put("x" + string(i)) }
main { let i = 0
    while i < 5700 { await w(i)
        i = i + 1 }
    print("done " + string(i)) }
EOF
is OV-08 "done 5700" "async fns that replace a module's variables do not use up the value handles"

cat > "$W/rows.naab" <<'EOF'
export let rows = [1, 2, 3]
export fn get() { return rows }
EOF
vm OV-09 --gc-threshold 50 --gc-stats <<'EOF'
import {get} from "./rows.naab"
use time
async fn w() { return get() }
main { let good = 0
    let r = 0
    while r < 20 { let f = w()
        time.sleep(0.02)
        let i = 0
        while i < 300 { let junk = [[i], {"k": [i]}]
            i = i + 1 }
        let v = await f
        if len(v) == 3 { good = good + 1 }
        r = r + 1 }
    print("good " + string(good)) }
EOF
STATS="$OUT$(tr -d '\r' < "$W/err")"
if [[ "$OUT" == "good 20|"* ]] && [[ "$STATS" =~ "Collections run: "[1-9][0-9]*,.*"values collected: 0"([^0-9]|$) ]]; then
    ok OV-09 "an async fn's result nobody has awaited yet survives the collector"
else bad OV-09 "an async fn's copies and the collector (rc=$RC)" "$STATS"; fi

# --- under a govern.json ---------------------------------------------------
mkdir -p "$W/con" "$W/taint"
for d in con taint; do cp "$W"/a.naab "$W"/b.naab "$W/$d/"; done
cat > "$W/con/govern.json" <<'EOF'
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "contracts": {"level": "hard", "functions": {"f": {"must_produce": [{"args": [], "expect": "a.f"}]}}}}
EOF
cat > "$W/taint/govern.json" <<'EOF'
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "taint_tracking": {"enabled": true, "level": "hard", "sources": ["env.get"], "sinks": ["print"]}}
EOF
for d in con taint; do
    python3 -c 'import json,sys; json.load(sys.stdin.buffer)' < "$W/$d/govern.json" || { echo "UNMEASURABLE: bad fixture"; exit 1; }
done
# gov DIR < program -> OUT RC
gov() { cat > "$W/$1/p.naab"; OUT=$(cd "$W/$1" && ON_T=tval timeout 60 "$NAAB" run p.naab 2>&1); RC=$?; }

gov con <<'EOF'
import {f} from "./a.naab"
import {b_f} from "./b.naab"
main { print("OUT=" + f()) }
EOF
if [ "$RC" -eq 0 ] && grep -q "^OUT=a.f" <<<"$OUT"; then ok OV-05 "must_produce on f tests the f the program imported"
else bad OV-05 "the contract tested another file's f (rc=$RC)" "$OUT"; fi
gov con <<'EOF'
import {a_f} from "./a.naab"
import {f} from "./b.naab"
main { print("OUT=" + f()) }
EOF
if [ "$RC" -eq 3 ] && grep -q "must_produce" <<<"$OUT"; then ok OV-05c "CONTROL: the same contract refuses the program that imports b's f"
else bad OV-05c "the contract did not refuse (rc=$RC)" "$OUT"; fi

cat > "$W/taint/t.naab" <<'EOF'
use env
export let v = env.get("ON_T")
export fn t_v() { return v }
EOF
gov taint <<'EOF'
import {v} from "./t.naab"
import {b_set} from "./b.naab"
main { b_set("clean")
    print("OUT=" + v) }
EOF
if [ "$RC" -eq 3 ] && ! grep -q "tval" <<<"$OUT" && grep -qi "taint" <<<"$OUT"; then
    ok OV-06 "a clean value in b's variable does not clean the program's tainted one"
else bad OV-06 "the tainted value reached the sink (rc=$RC)" "$OUT"; fi
gov taint <<'EOF'
import {v} from "./a.naab"
import {b_set} from "./b.naab"
use env
main { b_set(env.get("ON_T"))
    print("OUT=" + v) }
EOF
if [ "$RC" -eq 0 ] && grep -q "^OUT=a.v" <<<"$OUT"; then ok OV-06b "a tainted value in b's variable does not taint the program's clean one"
else bad OV-06b "the clean value was refused, or another one printed (rc=$RC)" "$OUT"; fi
gov taint <<'EOF'
import {v} from "./a.naab"
import {b_set} from "./b.naab"
main { b_set("clean")
    print("OUT=" + v) }
EOF
if [ "$RC" -eq 0 ] && grep -q "^OUT=a.v" <<<"$OUT"; then ok OV-06c "CONTROL: with nothing tainted it prints"
else bad OV-06c "the control was refused (rc=$RC)" "$OUT"; fi
refused() { [ "$RC" -eq 3 ] && ! grep -q "tval" <<<"$OUT" && grep -qi "taint" <<<"$OUT"; }
gov taint <<'EOF'
import {b_set, b_v} from "./b.naab"
use env
main { b_set(env.get("ON_T"))
    print("OUT=" + b_v()) }
EOF
if refused; then ok OV-06d "a tainted value a module keeps is tainted when it hands it back"
else bad OV-06d "the tainted value reached the sink (rc=$RC)" "$OUT"; fi
gov taint <<'EOF'
import {v} from "./t.naab"
async fn show() { print("OUT=" + v)
    return 1 }
main { await show() }
EOF
if refused; then ok OV-06e "an async fn's copy of a tainted variable is tainted"
else bad OV-06e "the tainted value reached the sink in an async fn (rc=$RC)" "$OUT"; fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
