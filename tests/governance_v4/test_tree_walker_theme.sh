#!/usr/bin/env bash
# ============================================================
# The tree-walker theme (audit and off: --tree-walk is refused under enforce)
# ============================================================
# Each arm runs the tree-walker under an audit config, beside its VM twin (or
# another control) in the same run. Records: docs/open-investigations.md.
#
#   TW-01  A286  a tainted file.write (named variable) is recorded ONCE on the
#                tree-walker, as on the VM; TW-01c the VM twin records once
#   TW-02  A83(e) a tainted EXPRESSION reaching file.write is recorded under
#                audit and the run continues (it ended, exit 1, nothing recorded)
#   TW-03  A83(d) an unknown mode loads as enforce with a warning; TW-03c a
#                known mode prints none
#   TW-04  A43(a) a fatal error keeps the grouped advisory summary on the
#                tree-walker; TW-04c the VM twin prints it
#   TW-05  A70(d) no govern.json: exit 4 on the tree-walker, as the VM;
#                TW-05c --no-governance waives it and the program runs
#   TW-06  A293  govern.json deleted, .naab_cache/ left: an INTEGRITY BLOCK
#                (exit 3) on the tree-walker with --no-governance; TW-06c the
#                same directory without .naab_cache/ runs
#   TW-07  A228  an async fn called through a dict field runs synchronously on
#                the tree-walker (no future, body before the caller's next
#                line); TW-07c the VM twin returns a future
#   TW-08  B11   a stdlib read then write completes a behavioural pattern on
#                the tree-walker; TW-08c a run that only reads does not, and
#                TW-08v the VM twin records it; TW-08p the record is the
#                pre-check's ("blocked before execution"), TW-08pv on the VM
#   TW-09  F36   agent.register_tool refuses a tree-walker function;
#                TW-09c the VM twin registers
#   TW-10  A55   a reload before a javascript group (the parallel path) is
#                applied to its blocks; TW-10c without a swap nothing is
#                recorded (needs the javascript executor)
#   TW-11  A220  a range ending at INT_MAX stops after its last value
#   TW-12  A59b  .sorted(fn) works on the tree-walker, as on the VM
#   TW-13  A67   a pipeline into a member call is refused with the remedy;
#                TW-13c the VM runs it
#
# KILL TABLE (each mutant built and run 2026-12-12; each turned its arm red)
#   K1  generic loop does not skip judged pairs (A286)        -> TW-01
#   K2  expression path returns "" without the engine (A83e)  -> TW-02
#   K3  unknown mode warning removed                          -> TW-03
#   K4  tree-walker inner catch does not flush (A43a)         -> TW-04
#   K5  tree-walker skips missingConfigExit                   -> TW-05, TW-06
#   K6  kTreeWalkerAsyncWorkers = true                        -> TW-07
#   K7  tree-walker BSD record (emitEvent) removed            -> TW-08
#   K8  register_tool accepts a tree-walker function          -> TW-09
#   K9  parallel path does not reload                         -> TW-10
#   K10 range loop counts in int again                        -> TW-11
#   K11 list .sorted branch removed                           -> TW-12
#   K12 pipeline member refusal removed                       -> TW-13
#   K13 tree-walker BSD pre-check (checkPreExecution) removed -> TW-08p
#   K14 a module check's (sink, argument) pair not noted      -> TW-01
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/config_swap.sh"

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> ${3:0:400}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
T="$(mktemp -d "${TMPDIR:-/tmp}/naab_twt_XXXXXX")"
cleanup() { stop_swap_operators 2>/dev/null; [ -n "${TWT_KEEP:-}" ] || rm -rf "$T"; }
trap cleanup EXIT

# run DIR ENGINE(vm|tw) PROGRAM_FILE [extra args...] -> OUT, RC
run() {
    local d="$1" eng="$2" p="$3"; shift 3
    local a=(run); [ "$eng" = tw ] && a+=(--tree-walk)
    OUT="$(cd "$d" && timeout 60 "$NAAB" "${a[@]}" "$@" "$p" 2>&1)"; RC=$?
}
# count RULE_SUBSTRING REPORT -> number of results whose rule contains it
count() {
    [ -f "$2" ] || { echo NOREPORT; return; }
    python3 -c "import json,sys
d=json.load(sys.stdin.buffer)
print(sum(1 for r in d.get('results',[]) if sys.argv[1] in r.get('rule','')))" "$1" < "$2"
}
audit_dir() {  # DIR EXTRA_JSON -> an audit project
    mkdir -p "$1"
    printf '{"version":"3.0","mode":"audit","security":{"sandbox_level":"elevated"}%s}\n' "${2:-}" > "$1/govern.json"
}

echo "=== A286 / A83(e): tree-walker taint at file.write ==="
TAINT=',"taint_tracking":{"enabled":true,"level":"hard","sources":["env.get"],"sinks":["file.write"]}'
D="$T/taint"; audit_dir "$D" "$TAINT"
cat > "$D/named.naab" <<'EOF'
use env
use file
main {
  let t = env.get("HOME")
  file.write("out_named.txt", t)
  print("AFTER_NAMED")
}
EOF
cat > "$D/expr.naab" <<'EOF'
use env
use file
main {
  file.write("out_expr.txt", env.get("HOME") + "!")
  print("AFTER_EXPR")
}
EOF
for e in vm tw; do
    rm -f "$D/r.json"; run "$D" "$e" named.naab --governance-report r.json
    eval "N_$e=\$(count taint_tracking.sink \"\$D/r.json\") NRC_$e=\$RC"
    rm -f "$D/r.json"; run "$D" "$e" expr.naab --governance-report r.json
    eval "E_$e=\$(count taint_tracking.sink \"\$D/r.json\") ERC_$e=\$RC EOUT_$e=\"\$OUT\""
done
if [ "$N_vm" = 1 ] && [ "$NRC_vm" = 0 ]; then
    pass TW-01c "the VM twin records the tainted named write once"
else fail TW-01c "CONTROL: the VM twin did not record once" "records=$N_vm rc=$NRC_vm"; fi
if [ "$N_tw" = 1 ] && [ "$NRC_tw" = 0 ]; then
    pass TW-01 "the tree-walker records the tainted named write once (A286)"
else fail TW-01 "the tree-walker recorded the tainted named write $N_tw times" "rc=$NRC_tw"; fi
if [ "$E_tw" = 1 ] && [ "$ERC_tw" = 0 ] && grep -q AFTER_EXPR <<<"$EOUT_tw" && [ -f "$D/out_expr.txt" ] \
   && grep -q 'expression contains untrusted data' <<<"$EOUT_tw"; then
    pass TW-02 "a tainted expression at file.write is recorded under audit and the run continues (A83(e)), as on the VM (records=$E_vm)"
else fail TW-02 "the tree-walker's expression path did not record and continue" "records=$E_tw rc=$ERC_tw ${EOUT_tw:0:200}"; fi

echo "=== A83(d): an unknown mode ==="
D="$T/mode"; mkdir -p "$D"
printf 'use env\nmain {\n  print("V=" + env.get("HOME"))\n}\n' > "$D/p.naab"
printf '{"version":"3.0","mode":"monitor","capabilities":{"env_vars":{"blocked_read":["HOME"]}}}\n' > "$D/govern.json"
run "$D" vm p.naab
if [ "$RC" = 3 ] && grep -q 'mode "monitor" is not a mode this engine knows -- this config is enforced' <<<"$OUT" \
   && ! grep -q '^V=' <<<"$OUT"; then
    pass TW-03 "an unknown mode is enforced and says so (A83(d))"
else fail TW-03 "no warning, or the config was not enforced" "rc=$RC ${OUT:0:300}"; fi
printf '{"version":"3.0","mode":"enforce","capabilities":{"env_vars":{"blocked_read":["HOME"]}}}\n' > "$D/govern.json"
run "$D" vm p.naab
if [ "$RC" = 3 ] && ! grep -q 'is not a mode this engine knows' <<<"$OUT"; then
    pass TW-03c "a known mode prints no warning (and the same refusal holds)"
else fail TW-03c "CONTROL: a warning for a known mode, or no refusal" "rc=$RC ${OUT:0:300}"; fi

echo "=== A43(a): the advisory summary on a fatal error ==="
D="$T/a43"; audit_dir "$D" ',"capabilities":{"functions":{"level":"advisory","default":{"allowed_actions":[]}}}'
cat > "$D/p.naab" <<'EOF'
use env
fn reader() {
  return env.get("HOME")
}
fn boom() {
  throw "boom"
}
main {
  let h = reader()
  boom()
}
EOF
run "$D" vm p.naab; vm_out="$OUT"; vm_rc=$RC
run "$D" tw p.naab; tw_out="$OUT"; tw_rc=$RC
if [ "$vm_rc" = 1 ] && grep -q 'Undeclared function effects (1)' <<<"$vm_out"; then
    pass TW-04c "the VM twin prints the summary on the fatal error"
else fail TW-04c "CONTROL: the VM twin printed no summary" "rc=$vm_rc ${vm_out:0:300}"; fi
if [ "$tw_rc" = 1 ] && grep -q 'Undeclared function effects (1)' <<<"$tw_out" && grep -q 'boom' <<<"$tw_out"; then
    pass TW-04 "the tree-walker keeps the grouped summary on a fatal error (A43(a))"
else fail TW-04 "the tree-walker dropped the summary on a fatal error" "rc=$tw_rc ${tw_out:0:300}"; fi

echo "=== A70(d), A293: no govern.json ==="
# Outside any project: TMPDIR may sit under a directory holding govern.json or
# .naab_cache/, which would change what both engines decide.
NG="$T/nogov"; mkdir -p "$NG"
printf 'main {\n  print("RAN")\n}\n' > "$NG/p.naab"
probe_up() {  # is there a govern.json or artifact above $1?
    local d="$1"; while [ "$d" != "/" ]; do
        [ -e "$d/govern.json" ] || [ -e "$d/govern.json.sig" ] || [ -e "$d/.naab_cache" ] && return 0
        d="$(dirname "$d")"; done; return 1; }
if probe_up "$NG"; then
    unm TW-05 "a govern.json or governance artifact sits above $NG"; unm TW-06 "same"
else
    run "$NG" vm p.naab; vrc=$RC
    run "$NG" tw p.naab; trc=$RC; tout="$OUT"
    if [ "$vrc" = 4 ] && [ "$trc" = 4 ] && ! grep -q RAN <<<"$tout"; then
        pass TW-05 "no govern.json: exit 4 on the tree-walker, as on the VM (A70(d))"
    else fail TW-05 "no govern.json did not give exit 4 on both engines" "vm=$vrc tw=$trc ${tout:0:200}"; fi
    run "$NG" tw p.naab --no-governance
    if [ "$RC" = 0 ] && grep -q RAN <<<"$OUT"; then
        pass TW-05c "--no-governance waives a missing config on the tree-walker"
    else fail TW-05c "CONTROL: the waived run did not run" "rc=$RC ${OUT:0:200}"; fi
    F2="$T/f2"; mkdir -p "$F2/.naab_cache"; cp "$NG/p.naab" "$F2/"
    run "$F2" tw p.naab --no-governance
    if [ "$RC" = 3 ] && grep -q 'INTEGRITY BLOCK: govern.json is missing' <<<"$OUT" && ! grep -q RAN <<<"$OUT"; then
        pass TW-06 "a deleted govern.json with .naab_cache/ left is an INTEGRITY BLOCK on the tree-walker under --no-governance (A293)"
    else fail TW-06 "the tree-walker ran a project whose govern.json was deleted" "rc=$RC ${OUT:0:200}"; fi
fi

echo "=== A228: an async fn through a dict field ==="
D="$T/a228"; audit_dir "$D"
cat > "$D/p.naab" <<'EOF'
async fn later() {
  print("IN-ASYNC")
  return 3
}
main {
  let d = {"h": later}
  let f = d.h()
  print("AFTER-CALL TY=" + typeof(f))
  print("V=" + string(await f))
}
EOF
run "$D" vm p.naab; vm_out="$OUT"
run "$D" tw p.naab; tw_out="$OUT"
if grep -q 'TY=future' <<<"$vm_out" && grep -q 'V=3' <<<"$vm_out"; then
    pass TW-07c "the VM twin returns a future"
else fail TW-07c "CONTROL: the VM twin returned no future" "${vm_out:0:200}"; fi
order="$(grep -oE 'IN-ASYNC|AFTER-CALL' <<<"$tw_out" | tr '\n' ' ')"
if grep -q 'TY=int' <<<"$tw_out" && grep -q 'V=3' <<<"$tw_out" && [ "$order" = "IN-ASYNC AFTER-CALL " ]; then
    pass TW-07 "on the tree-walker the call runs synchronously, as a call by name does (A228)"
else fail TW-07 "the dict-field call reached the tree-walker's async worker" "order='$order' ${tw_out:0:200}"; fi

echo "=== B11: behavioural sequences on the tree-walker ==="
D="$T/b11"; audit_dir "$D" ',"behavioral_sequences":{"enabled":true,"patterns":[{"name":"read_then_write","sequence":["file.read","file.write"],"max_gap":5,"level":"hard"}]}'
echo hello > "$D/in.txt"
printf 'use file\nmain {\n  let x = file.read("in.txt")\n  file.write("out.txt", x)\n  print("DONE")\n}\n' > "$D/rw.naab"
printf 'use file\nmain {\n  let x = file.read("in.txt")\n  print("DONE")\n}\n' > "$D/r.naab"
# pre RULE PHRASE REPORT -> number of results of RULE whose message has PHRASE
pre() {
    [ -f "$3" ] || { echo NOREPORT; return; }
    python3 -c "import json,sys
d=json.load(sys.stdin.buffer)
print(sum(1 for r in d.get('results',[]) if sys.argv[1] in r.get('rule','') and sys.argv[2] in r.get('message','')))" "$1" "$2" < "$3"
}
for e in vm tw; do
    rm -f "$D/rep.json"; run "$D" "$e" rw.naab --governance-report rep.json
    eval "B_$e=\$(count read_then_write \"\$D/rep.json\")"
    eval "P_$e=\$(pre read_then_write 'blocked before execution' \"\$D/rep.json\")"
done
rm -f "$D/rep.json"; run "$D" tw r.naab --governance-report rep.json; B_ro=$(count read_then_write "$D/rep.json")
[ "$B_vm" = 1 ] && pass TW-08v "the VM twin records the pattern" || fail TW-08v "CONTROL: the VM twin did not" "records=$B_vm"
[ "$B_tw" = 1 ] && pass TW-08 "the tree-walker records a read then a write as the pattern (B11)" \
    || fail TW-08 "the tree-walker recorded no stdlib sequence" "records=$B_tw"
[ "$B_ro" = 0 ] && pass TW-08c "a read alone completes nothing" || fail TW-08c "CONTROL: a read alone completed the pattern" "records=$B_ro"
# The pre-check's own record names the action it would have stopped; the
# post-call record alone completes the pattern too, so TW-08 cannot tell them
# apart (audit refuses nothing, so the pre-check is seen only in its record).
[ "$P_vm" = 1 ] && pass TW-08pv "the VM twin's record is the pre-check's" \
    || fail TW-08pv "CONTROL: the VM twin's record is not the pre-check's" "pre=$P_vm"
[ "$P_tw" = 1 ] && pass TW-08p "the tree-walker's record is the pre-check's (B11)" \
    || fail TW-08p "the tree-walker ran no pre-check" "pre=$P_tw"

echo "=== F36: tools on the tree-walker ==="
D="$T/f36"; audit_dir "$D"
cat > "$D/p.naab" <<'EOF'
use agent
fn lookup(q) {
  return "R:" + q
}
main {
  try {
    agent.register_tool("lookup", lookup, {"description": "look up", "parameters": {"q": {"type": "string"}}})
    print("REGISTERED")
  } catch (e) {
    print("REFUSED: " + string(e))
  }
}
EOF
run "$D" vm p.naab
grep -q '^REGISTERED' <<<"$OUT" && pass TW-09c "the VM twin registers the tool" || fail TW-09c "CONTROL: the VM did not register" "${OUT:0:200}"
run "$D" tw p.naab
if grep -q 'REFUSED: .*cannot register a tool on this engine' <<<"$OUT"; then
    pass TW-09 "agent.register_tool refuses a tree-walker function (F36)"
else fail TW-09 "the tree-walker registered a tool that can never run" "${OUT:0:200}"; fi

echo "=== A55: a reload before a javascript group ==="
D="$T/a55"; mkdir -p "$D"
printf '{"version":"3.0","mode":"audit","languages":{"blocked":["javascript"]}}\n' > "$D/next.json"
mk_a55() {  # SWAP(1|0)
    local req=""
    [ "$1" = 1 ] && req="file.write(\".swapq/.swap_req\", \"$D/next.json\t$D/govern.json\n\")
  file.write(\".swapq/.swap_req.ready\", \"\")"
    cat > "$D/p.naab" <<EOF
use file
use time
main {
  time.sleep(1.2)
  $req
  let i = 0
  while (!file.exists(".swapq/.swap_done") && i < 200 && $1 == 1) {
    time.sleep(0.05)
    i = i + 1
  }
  print("SWAPPED=" + string(file.exists(".swapq/.swap_done")))
  let v = <<javascript
6 * 7
>>
  print("JS=" + string(v))
}
EOF
}
printf '{"version":"3.0","mode":"audit"}\n' > "$D/govern.json"
mk_a55 0; start_swap_operator "$D"; run "$D" tw p.naab; o0="$OUT"
printf '{"version":"3.0","mode":"audit"}\n' > "$D/govern.json"
mk_a55 1; start_swap_operator "$D"; run "$D" tw p.naab; o1="$OUT"
if ! grep -q 'JS=42' <<<"$o0$o1"; then
    unm TW-10 "the javascript executor did not run here"
elif ! grep -q 'SWAPPED=true' <<<"$o1"; then
    fail TW-10 "the operator did not swap the config (harness)" "${o1:0:300}"
elif ! cmp -s "$D/govern.json" "$D/next.json"; then
    # The operator marks a request done even when its copy failed; where the
    # file could not be replaced under a running program (Windows, 0304af3a)
    # the reload is not measurable here.
    unm TW-10 "the config file was not replaced under the running program (the reload is not measurable here)"
elif grep -q 'AUDIT languages.blocked' <<<"$o0"; then
    fail TW-10c "CONTROL: a refusal recorded with no swap" "${o0:0:300}"
elif grep -q 'AUDIT languages.blocked' <<<"$o1"; then
    pass TW-10 "a reload before a javascript group applies to its blocks (A55); TW-10c without a swap nothing is recorded"
else fail TW-10 "the parallel path did not apply the reload" "${o1:0:300}"; fi

echo "=== A220, A59b, A67: language on the tree-walker ==="
D="$T/lang"; audit_dir "$D"
cat > "$D/p.naab" <<'EOF'
use string
main {
    let n = 0
    for i in 2147483646..=2147483647 {
        n = n + 1
        if n > 5 { break }
    }
    print("RANGE=" + string(n))
    let a = [3, 1, 2]
    try { print("SORTED=" + string(a.sorted(fn(x, y) { return x - y })) + " A=" + string(a)) } catch (e) { print("SORTED=ERR") }
    try { print("PIPE=" + ("hello world" |> string.upper())) } catch (e) { print("PIPE=ERR " + string(e)) }
}
EOF
run "$D" vm p.naab; vm_out="$OUT"
run "$D" tw p.naab; tw_out="$OUT"
grep -q '^RANGE=2$' <<<"$tw_out" && pass TW-11 "a range ending at INT_MAX stops after its last value (A220; VM: $(grep -o 'RANGE=[0-9]*' <<<"$vm_out"))" \
    || fail TW-11 "the range ran past INT_MAX" "$(grep RANGE <<<"$tw_out")"
if grep -q '^SORTED=\[1, 2, 3\] A=\[3, 1, 2\]$' <<<"$tw_out" && grep -q '^SORTED=\[1, 2, 3\] A=\[3, 1, 2\]$' <<<"$vm_out"; then
    pass TW-12 ".sorted(fn) returns a sorted copy on the tree-walker, as on the VM (A59b)"
else fail TW-12 ".sorted(fn) differs between the engines" "tw=$(grep SORTED <<<"$tw_out") vm=$(grep SORTED <<<"$vm_out")"; fi
grep -q '^PIPE=HELLO WORLD$' <<<"$vm_out" && pass TW-13c "the VM runs the pipeline into a member call" \
    || fail TW-13c "CONTROL: the VM did not run it" "$(grep PIPE <<<"$vm_out")"
if grep -q 'PIPE=ERR .*a pipeline cannot feed a member call' <<<"$tw_out" && grep -q 'string.upper("hi")' <<<"$tw_out"; then
    pass TW-13 "the tree-walker refuses a pipeline into a member call with the remedy (A67)"
else fail TW-13 "no refusal naming the remedy" "$(grep -A2 PIPE <<<"$tw_out" | head -3)"; fi

echo
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
