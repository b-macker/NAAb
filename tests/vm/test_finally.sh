#!/usr/bin/env bash
# ============================================================
# test_finally.sh -- a finally block runs whatever leaves the statement (A351)
#
# On the default engine `return`, `break` and `continue` in a try or catch block
# skipped the finally block without a word, and an error raised in a catch
# block skipped it on both engines. The rule both engines now follow:
#   - the finally block runs on every way out except a governance hard block;
#   - what was under way goes on after it: the returned value was computed
#     before it, and its own return does not replace a return or an error, nor
#     its break or continue anything;
#   - an error raised in it replaces whatever was under way.
# Every program runs on both engines against one expected output. The closure
# arms (A355) are a second defect in the same code: leaving a try or loop body
# early left a captured variable pointing at the stack.
#
#   FN-00..  the ways out, one program each (FN-00* pass on the old build too)
#   FC-*     closures and locals left behind (A355)
#   FU-*     an error nobody catches, and process.exit(), keep their meaning
#   FT-*     taint: the returned value keeps its own, the block reads the outer
#            variable, not a try-block variable of the same name
#   FG-*     a hard block runs nothing more; a contract still judges the result
#   FD-01    debug.env() does not list the compiler's own locals
#
# KILL TABLE (observed 2026-12-23; each mutant switched on in one build, this
# suite run against it; without a mutant: 82 passed; on master 3e6b4dfa 43 fail). VM compiler and runtime:
#   a return ignores the open finally blocks          FN-01 -02 -03 -08 and 10 more
#   a break or continue ignores them                  FN-04 -05 -06 -09 and 5 more
#   the catch block is not guarded                    FN-07 -11 -25 -30 -31 FU-01 -02 -03
#   the guard's error is not a collector root         FN-34
#   delivery does not close captured variables        FC-03
#   OP_TRUNCATE does not close them                   FC-01 FC-02 FC-04
#   a replaced error stays in pending_errors_         FN-36
#   an early exit leaves the statement's own handler  FN-35
#   OP_CHECK_RETURN does nothing                      FN-28
#   a return in finally replaces what is pending      FN-20 FN-21
#   a break in finally replaces it                    FN-23 FN-24
#   the kept trace is dropped                         FU-02c
#   debug.env() lists the hidden slots                FD-01
#   a delivered error's taint is dropped              FT-02
# Tree-walker:
#   the flags are not cleared before the block        FN-09 -10 -27 FC-04
#   the value's taint is not put back                 FT-04
#   an error in catch skips the block                 FN-07 -11 -25 -30 -31
#   the value is not put back                         FN-01 -02 -08 and 9 more
#   a return in finally wins                          FN-20
# Not caught by any arm: callNaabFunction() no longer dropping a callback's
# pending errors. Only a native caller that swallows the callback's exception
# while a finally block is itself running could show it; every other way out
# is delivered to a handler, which drops them too.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
[ -x "$NAAB" ] || { echo "FAIL: $NAAB not built"; exit 1; }
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
cd "$W" || exit 1
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  PASS: $1"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL: $1"; echo "        expected: ${2//$'\n'/ | }"; echo "        got:      ${3//$'\n'/ | }"; }

# both NAME EXPECTED < program: stdout on each engine, exit 0
both() {
    local name=$1 want=$2 got rc e
    cat > "$name.naab"
    for e in vm tree-walk; do
        got="$(timeout 30 "$NAAB" "$name.naab" --no-governance $([ $e = vm ] || echo --$e) 2>err.txt)"; rc=$?
        got="${got//$'\r'/}"
        if [ "$got" = "$want" ] && [ $rc -eq 0 ]; then ok "$name [$e]"; else bad "$name [$e] rc=$rc" "$want" "$got"; fi
    done
}

echo "=== finally: every way out ==="
both FN-00a-end $'T\nF\nafter' <<'E'
main { try { print("T") } catch (e) { print("C") } finally { print("F") } print("after") }
E
both FN-00b-caught $'C x\nF\nafter' <<'E'
main { try { throw "x" } catch (e) { print("C", e) } finally { print("F") } print("after") }
E
both FN-01-return $'F\nT' <<'E'
fn f() { try { return "T" } catch (e) { return "C" } finally { print("F") } }
main { print(f()) }
E
both FN-02-return-in-catch $'F\nC' <<'E'
fn f() { try { throw "x" } catch (e) { return "C" } finally { print("F") } }
main { print(f()) }
E
both FN-03-bare-return $'F\nnull' <<'E'
fn f() { try { return } catch (e) { } finally { print("F") } print("not reached") }
main { print(f()) }
E
both FN-04-break $'B 0\nF 0\nF 1\nEND' <<'E'
main { for i in 0..3 { try { if i == 1 { break } print("B", i) } catch (e) { } finally { print("F", i) } } print("END") }
E
both FN-05-continue $'B 0\nF 0\nF 1\nB 2\nF 2\nEND' <<'E'
main { for i in 0..3 { try { if i == 1 { continue } print("B", i) } catch (e) { } finally { print("F", i) } } print("END") }
E
both FN-06-while $'F 1\nF 2\nF 3\nEND 3' <<'E'
main { let i = 0 while true { i = i + 1 try { if i < 3 { continue } throw "x" } catch (e) { break } finally { print("F", i) } } print("END", i) }
E
both FN-07-error-in-catch $'F\nO b' <<'E'
main { try { try { throw "a" } catch (e) { throw "b" } finally { print("F") } } catch (o) { print("O", o) } }
E
both FN-08-nested $'F1\nF2\nF3\nT' <<'E'
fn f() { try { try { try { return "T" } catch (e) { } finally { print("F1") } } catch (e) { } finally { print("F2") } } catch (e) { print("X") } finally { print("F3") } return "END" }
main { print(f()) }
E
both FN-09-whole-block $'F1\nF2\nL 0\nL 1\nEND' <<'E'
main { for i in 0..2 { try { break } catch (e) { } finally { print("F1") print("F2") for j in 0..2 { print("L", j) } } } print("END") }
E
both FN-10-loop-in-finally $'F 0\nF 2\nT' <<'E'
fn f() { try { return "T" } catch (e) { } finally { for i in 0..9 { if i == 1 { continue } if i == 3 { break } print("F", i) } } }
main { print(f()) }
E
both FN-11-try-in-finally $'in c\nF2\nO b' <<'E'
fn f() { try { throw "a" } catch (e) { throw "b" } finally { try { throw "c" } catch (x) { print("in", x) } finally { print("F2") } } }
main { try { f() } catch (o) { print("O", o) } }
E

echo "=== finally: what wins ==="
both FN-20-return-in-finally $'T FIN END' <<'E'
fn f() { try { return "T" } catch (e) { } finally { return "FIN" } }
fn g() { try { let a = 1 } catch (e) { } finally { return "FIN" } return "END" }
fn h() { try { let a = 1 } catch (e) { } finally { let b = 2 } return "END" }
main { print(f(), g(), h()) }
E
both FN-21-return-in-finally-keeps-error $'O b' <<'E'
fn f() { try { throw "a" } catch (e) { throw "b" } finally { return "FIN" } }
main { try { print(f()) } catch (o) { print("O", o) } }
E
both FN-22-return-in-finally-over-break $'FIN' <<'E'
fn f() { for i in 0..3 { try { break } catch (e) { } finally { return "FIN" } } return "END" }
main { print(f()) }
E
# The caller's loop goes on: the tree-walker's break flag used to leak out of f.
both FN-23-break-in-finally $'T 0\nT 1\nT 2' <<'E'
fn f() { for i in 0..3 { try { return "T" } catch (e) { } finally { break } } return "END" }
main { for j in 0..3 { print(f(), j) } }
E
both FN-24-break-and-continue $'F 0\nEND\nF 0\nF 1\nEND\nF 0\nEND' <<'E'
main {
  for i in 0..2 { try { break } catch (e) { } finally { print("F", i) continue } } print("END")
  for i in 0..2 { try { continue } catch (e) { } finally { print("F", i) break } } print("END")
  for i in 0..2 { try { let a = 1 } catch (e) { } finally { print("F", i) break } } print("END")
}
E
both FN-25-error-in-finally $'O c\nO FT\nagain\ndone' <<'E'
fn f() { try { throw "a" } catch (e) { throw "b" } finally { throw "c" } }
fn g() { try { return "T" } catch (e) { return "own catch" } finally { throw "FT" } }
main { try { f() } catch (o) { print("O", o) } try { print(g()) } catch (o) { print("O", o) } try { throw "again" } catch (e) { print(e) } finally { print("done") } }
E
both FN-26-value-first $'1' <<'E'
fn f() { let x = 1 try { return x } catch (e) { } finally { x = 2 } }
main { print(f()) }
E
both FN-27-outer-name $'F outer 1\ninner' <<'E'
fn f() { let x = "outer" try { let x = "inner" let y = 5 return x } catch (e) { } finally { let z = 1 print("F", x, z) } }
main { print(f()) }
E
# A wrong return type is still the try's own catch's to handle, once.
both FN-28-return-type $'own\nF\n1' <<'E'
fn f() -> int { try { return "x" } catch (e) { print("own") return 1 } finally { print("F") } }
main { try { print(f()) } catch (e) { print("outer") } }
E

echo "=== finally: callbacks, async, many passes ==="
both FN-30-callback $'F 1\nF 2\n[10, 20]\nG\nO b\n[4]' <<'E'
use array
main { print(array.map_fn([1, 2], fn(x) { try { return x * 10 } catch (e) { } finally { print("F", x) } }))
 try { array.map_fn([1], fn(x) { try { throw "a" } catch (e) { throw "b" } finally { print("G") } }) } catch (o) { print("O", o) }
 print(array.map_fn([3], fn(x) { return x + 1 })) }
E
both FN-31-async $'F\nT\nG\nO b' <<'E'
async fn f() { try { return "T" } catch (e) { } finally { print("F") } }
async fn g() { try { throw "a" } catch (e) { throw "b" } finally { print("G") } }
main { print(await f()) try { print(await g()) } catch (e) { print("O", e) } }
E
both FN-32-many $'300200\nO last' <<'E'
main { let n = 0 for i in 0..300 { try { if i % 3 == 0 { continue } if i % 3 == 1 { throw "x" } n = n + 1 } catch (e) { n = n + 1 } finally { n = n + 1000 } } print(n)
 try { throw "last" } catch (e) { print("O", e) } }
E
# Copying the block into every way out would double per level here: 2^24 copies.
NEST='print("X")'; for _ in $(seq 24); do NEST="try { return 1 } catch (e) { } finally { $NEST }"; done
both FN-33-deep-finally $'X\n1' <<<"fn f() { $NEST } main { print(f()) }"

both FN-35-own-catch $'O z1\nO z2\nO z3' <<'E'
fn a() { try { return 1 } catch (e) { print("OWN CATCH", e) } finally { throw "z1" } }
fn b() { for i in 0..2 { try { break } catch (e) { print("OWN CATCH", e) } finally { throw "z2" } } }
fn c() { try { throw "x" } catch (e) { return 1 } finally { throw "z3" } }
main { try { a() } catch (o) { print("O", o) } try { b() } catch (o) { print("O", o) } try { c() } catch (o) { print("O", o) } }
E
# An error replaced by another inside the block must not come back as the one
# the outer statement was holding.
both FN-36-replaced-inside $'inner c\nO X' <<'E'
fn f() { try { throw "a" } catch (e) { throw "X" } finally { try { try { throw "a2" } catch (e) { throw "b" } finally { throw "c" } } catch (e) { print("inner", e) } } }
main { try { f() } catch (o) { print("O", o) } }
E
# The error waiting for the block is reachable only from the engine: a collection
# during the block must not take it for garbage and empty it.
cat > FN-34-gc.naab <<'E'
fn f() { try { throw "a" } catch (e) { throw {"code": 7, "why": ["kept"]} } finally { let n = 0 for i in 0..20000 { let l = [i, [i]] n = n + 1 } print("F", n) } }
main { try { f() } catch (o) { print("O", o["code"], o["why"]) } }
E
got="$(timeout 60 "$NAAB" run --gc-threshold 1 --gc-stats FN-34-gc.naab --no-governance 2>/dev/null)"; got="${got//$'\r'/}"
if grep -q 'Collections run: 0,' <<<"$got"; then echo "  UNMEASURABLE: FN-34: no collection ran: $(tail -1 <<<"$got")"
elif [ "$(grep -v '^\[GC\]' <<<"$got")" = $'F 20000\nO 7 [kept]' ]; then ok "FN-34-gc"; else bad "FN-34-gc" "F 20000 | O 7 [kept]" "$got"; fi

echo "=== closures and locals left behind (A355) ==="
both FC-01-break $'10' <<'E'
main { let fs = [] for i in 0..3 { let k = 10 + i fs.push(fn() { return k }) break } let a = "A" let b = "B" let c = "C" print(fs[0]()) }
E
both FC-02-continue $'10 11 12' <<'E'
main { let fs = [] for i in 0..3 { let k = 10 + i fs.push(fn() { return k }) continue } let a = "A" let b = "B" let c = "C" print(fs[0](), fs[1](), fs[2]()) }
E
both FC-03-throw $'77\n77' <<'E'
main { let fs = [] try { let k = 77 fs.push(fn() { return k }) throw "x" } catch (e) { let q = "Q" print(fs[0]()) } let a = "A" let b = "B" print(fs[0]()) }
E
both FC-04-finally $'0 100 7 107' <<'E'
main { let fs = [] for i in 0..2 { let k = i * 7 try { fs.push(fn() { return k }) if i == 0 { continue } } catch (e) { } finally { let k2 = k + 100 fs.push(fn() { return k2 }) } } let a = 1 let b = 2 print(fs[0](), fs[1](), fs[2](), fs[3]()) }
E
MANY=""; for i in $(seq 300); do MANY+="let v$i = $i "; done
both FC-05-300-locals $'7 8 300' <<<"main { let a = 7 let r = 0 for i in 0..2 { $MANY r = v300 break } let b = 8 print(a, b, r) }"

echo "=== uncaught errors and process.exit ==="
# solo NAME WANT_RC WANT_STDOUT_FIRST PATTERN < program, on the VM
solo() {
    local name=$1 want_rc=$2 first=$3 pat=$4 out rc
    cat > "$name.naab"
    out="$(timeout 30 "$NAAB" "$name.naab" --no-governance 2>&1)"; rc=$?; out="${out//$'\r'/}"
    local seen; seen="$(grep -vE '^\[|WITHOUT governance|To enforce governance|^$' <<<"$out" | head -1)"
    if [ $rc -eq "$want_rc" ] && [ "$seen" = "$first" ] && grep -qE "$pat" <<<"$out"; then ok "$name"
    else bad "$name rc=$rc (want $want_rc)" "$first ... $pat" "$out"; fi
}
solo FU-01-uncaught 1 F 'Uncaught exception: b' <<'E'
fn f() { try { throw "a" } catch (e) { throw "b" } finally { print("F") } }
main { f() }
E
# The trace names where the error was raised (line 4), not the finally block.
solo FU-02-trace 0 F 'Index 9 out of bounds' <<'E'
fn f() {
  try { throw "a" }
  catch (e) {
    let z = [1][9]
  }
  finally { print("F") }
}
main { try { f() } catch (o) { print(o.message) } }
E
# A library error gets its trace where it is caught, so the guard keeps the one
# made in the catch block (line 3) for the catch that shows it.
cat > FU-02c.naab <<'E'
fn f() { try { throw "a" }
  catch (e) {
    let z = json.parse("{")
  }
  finally { print("F") }
}
main { try { f() } catch (o) { print(o.message) } }
E
got="$(timeout 30 "$NAAB" FU-02c.naab --no-governance 2>&1)"
if grep -q 'f() \[.*FU-02c.naab:3\]' <<<"$got"; then ok "FU-02c a library error's trace names line 3"; else bad "FU-02c" "at f() [...:3]" "$got"; fi
if grep -q 'FU-02-trace.naab:4\]' <<<"$(timeout 30 "$NAAB" FU-02-trace.naab --no-governance 2>&1)"; then ok "FU-02b the trace names line 4"; else bad "FU-02b" "line 4" "$(timeout 30 "$NAAB" FU-02-trace.naab --no-governance 2>&1 | grep naab:)"; fi
solo FU-03-exit-in-catch 5 F '^F$' <<'E'
use process
main { try { throw "a" } catch (e) { process.exit(5) } finally { print("F") } print("not reached") }
E

echo "=== taint, hard blocks, contracts ==="
mkdir -p gov && cd gov || exit 1
echo s > secret; echo o > open
cat > govern.json <<'E'
{"mode": "enforce", "security": {"sandbox_level": "elevated"},
 "taint_tracking": {"enabled": true, "level": "hard", "sources": ["env.get"], "sinks": ["file.write"], "sanitizers": ["int"]},
 "capabilities": {"filesystem": {"mode": "write", "blocked_paths": ["./secret"]}},
 "contracts": {"level": "hard", "functions": {"pos": {"ensures": "result > 0"}}}}
E
export FN_VAR=from-the-environment
# gov NAME WANT_RC PATTERN NOT_PATTERN < program: refused or passed under enforce
gov() {
    local name=$1 want_rc=$2 pat=$3 not=$4 out rc
    rm -f out.txt; cat > "$name.naab"
    out="$(timeout 30 "$NAAB" "$name.naab" 2>&1)"; rc=$?; out="${out//$'\r'/}"
    if [ $rc -eq "$want_rc" ] && grep -qE "$pat" <<<"$out" && { [ -z "$not" ] || ! grep -qE "$not" <<<"$out"; }; then ok "$name"
    else bad "$name rc=$rc (want $want_rc)" "$pat, not: $not" "$(tail -15 <<<"$out")"; fi
}
gov FT-01-returned-value 3 'Taint tracking violation' '^WROTE' <<'E'
use env
use file
fn f() { try { return env.get("FN_VAR") } catch (e) { } finally { let c = string(1) } }
main { let v = f() file.write("out.txt", v) print("WROTE") }
E
gov FT-01c-clean-value 0 '^WROTE' '' <<'E'
use env
use file
fn f() { let t = env.get("FN_VAR") try { return "ok" } catch (e) { } finally { let c = t } }
main { let v = f() file.write("out.txt", v) print("WROTE") }
E
gov FT-02-error-value 3 'Taint tracking violation' '^WROTE' <<'E'
use env
use file
fn f() { try { throw "a" } catch (e) { throw env.get("FN_VAR") } finally { let c = string(1) } }
main { try { f() } catch (v) { file.write("out.txt", v) print("WROTE") } }
E
gov FT-03-outer-tainted 3 'Taint tracking violation' '^WROTE' <<'E'
use env
use file
fn f() { let x = env.get("FN_VAR") try { let x = "clean" return "r" } catch (e) { } finally { file.write("out.txt", x) print("WROTE") } }
main { f() }
E
gov FT-03c-outer-clean 0 '^WROTE' '' <<'E'
use env
use file
fn f() { let x = "clean" try { let x = env.get("FN_VAR") return "r" } catch (e) { } finally { file.write("out.txt", x) print("WROTE") } }
main { f() }
E
# The tree-walker keeps a return's taint in one flag, which a call in the block
# rewrites. It runs under audit only, where a violation is reported.
mkdir -p audit; sed 's/"enforce"/"audit"/' govern.json > audit/govern.json
cp FT-01-returned-value.naab audit/t.naab; cp FT-01c-clean-value.naab audit/c.naab
o1="$(cd audit && timeout 30 "$NAAB" --tree-walk t.naab 2>&1)"; o2="$(cd audit && timeout 30 "$NAAB" --tree-walk c.naab 2>&1)"
if grep -q 'Taint tracking violation' <<<"$o1" && ! grep -q 'Taint tracking violation' <<<"$o2" && grep -q WROTE <<<"$o2"; then ok "FT-04-tree-walk"
else bad "FT-04-tree-walk" "a violation for the tainted value only" "$(tail -4 <<<"$o1") / $(tail -4 <<<"$o2")"; fi
gov FG-01-hard-block 3 'secret' 'FINALLY RAN' <<'E'
use file
main { try { throw "a" } catch (e) { let v = file.read("secret") } finally { print("FINALLY RAN") } }
E
gov FG-01c-allowed 0 'FINALLY RAN' '' <<'E'
use file
main { try { throw "a" } catch (e) { let v = file.read("open") } finally { print("FINALLY RAN") } }
E
gov FG-02-ensures 3 'ensures does not hold' '^-3$' <<'E'
fn pos(x) { try { return x } catch (e) { return 1 } finally { print("F") } }
main { print(pos(3)) print(pos(0 - 3)) }
E
cd "$W" || exit 1
cat > dbg.naab <<'E'
use debug
main { let mine = 1 try { let d = debug.env() print(d) } catch (e) { } finally { print("F") } }
E
out="$(timeout 30 "$NAAB" dbg.naab --no-governance 2>&1)"
if grep -q 'mine' <<<"$out" && ! grep -q '__finally' <<<"$out"; then ok "FD-01-debug-env"; else bad "FD-01-debug-env" "mine, no __finally" "$out"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
