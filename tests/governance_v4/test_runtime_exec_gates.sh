#!/usr/bin/env bash
# ============================================================
# test_runtime_exec_gates.sh -- code run through a persistent runtime's
# .exec("...") meets the checks an inline block meets (A358)
#
# THE DEFECT
#
# `runtime r = LANG.start()` then `r.exec(text)` runs foreign code as an inline
# <<LANG ...>> block does, through its own branch in each engine. 59d4cf69 gave
# that branch the block's text checks and the block count; it never made the
# other calls the inline route makes: the taint sink, the rate limit, the
# sequence event, the mid-run reload, and the mark an inline block's result
# carries. Observed on master 5275abbc, each beside the inline block refused.
#
# ARMS. Each gate: the inline block refused (…i, the reference that the config
# refuses at all), the .exec() refused (the subject), and a .exec() the same
# config must let run (…c). "Refused" is exit 3, the rule named, and the code's
# own result absent; "ran" is the result printed.
#   T  taint: tainted text at the language's sink. Tc: untainted text. Ts: the
#      language is not a sink. Tz: a sanitized value. Tsh: a shell runtime, read
#      through a file the command would have written.
#   U  the result is untrusted: written to a file sink. Uc: a literal is not.
#      Ub: a value .exec() hands back unrun keeps its mark (Ubi: without it).
#   R  limits.rate.max_polyglot_per_second, five calls at a limit of two.
#      Rc: under a limit of 100. Rm: inline blocks and .exec() share the count.
#   B  a two-step pattern ending in a process start. Bc: the last step alone.
#      Bsh: a shell runtime is the shell_exec event, as a shell block is.
#   L  an operator tightens govern.json between two .exec() calls, with no
#      inline block in between. L: banned text. Lg: a shell runtime when shell
#      is switched off. Lo: a php, ruby or node runtime then, which only the
#      language gate refuses. Lc: an edit that names nothing the call uses.
#   TW the tree-walker (audit): the same findings recorded, the run going on.
#   N  no project: .exec() runs as before.
# Red first (observed, master 5275abbc): the 17 subject arms (T Te Tsh U Ub R Rm
# B Bsh L Lg Lo TWt TWr TWb TWu TWl) fail; the 15 references and controls pass.
#
# Kill table (observed 2026-12-24: each mutant alone, switched on by an
# environment variable in one scratch build; with none switched on all pass):
#   default engine: no reload before the text              L Lg Lo
#     no rate limit                                        R Rm
#     no taint sink; the sink under another name           T Te Tsh
#     every text judged tainted                            Tc Tz
#     no sequence event                                    B Bsh
#     the language gate not asked again                    Lo
#     the result not marked                                U
#     an unrun value's mark dropped                        Ub
#   a shell runtime's event recorded as a process start    Bsh
#   tree-walker: no reload | rate | sink | event | mark    TWl TWr TWt TWb TWu
#
# Not covered: the tree-walker's inline blocks (A362, audit and off only).
# ============================================================
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NAAB="${1:-${NAAB_OVERRIDE:-$ROOT/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$ROOT/tests/helpers/trust_setup.sh"; isolate_trust_store
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY
[ -x "$NAAB" ] || { echo "  FAIL [pre] naab-lang not built at $NAAB"; exit 1; }
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_rxg_XXXXXX"); trap 'rm -rf "${W:?}"' EXIT
export RXG_VALUE="6 * 7"
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -6 | sed 's/^/       -> /'; }
has() { grep -qF -- "$1" <<<"$OUT"; }

E='"version":"5.0","mode":"enforce"'
SH='"security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true}}'
# run NAME CONFIG PROGRAM: a project of its own per arm. A shell command leaves
# its mark in o/, because a confined child cannot create a file beside govern.json.
run() { local d="$W/$1"; mkdir -p "$d/o"; printf '%s\n' "$2" > "$d/govern.json"; printf '%s\n' "$3" > "$d/p.naab"
        RC=0; OUT=$(cd "$d" && timeout 60 "$NAAB" p.naab 2>&1) || RC=$?; }
refused() { if [ "$RC" = 3 ] && has "$3" && ! has "RAN:"; then pass "$1" "$2"; else fail "$1" "not refused: $2 (rc=$RC)" "$OUT"; fi; }
ran()     { if [ "$RC" = 0 ] && has "$3"; then pass "$1" "$2"; else fail "$1" "did not run: $2 (rc=$RC)" "$OUT"; fi; }

# --- can a runtime run here at all --------------------------------------------
run pre "{$E,$SH}" 'main { runtime j = javascript.start()
print("RAN:" + string(j.exec("6 * 7"))) }'
if ! { [ "$RC" = 0 ] && has "RAN:42"; }; then
    unm pre "no JavaScript runtime in this build: $(tail -2 <<<"$OUT" | tr '\n' ' ')"
    echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 0
fi
pass pre "CONTROL a JavaScript runtime runs its text"
run presh "{$E,$SH}" 'use file
main { runtime s = shell.start()
s.exec("echo x > o/mark.txt") print("RAN:" + string(file.exists("o/mark.txt"))) }'
SHELL_OK=0; if [ "$RC" = 0 ] && has "RAN:true"; then SHELL_OK=1; fi

# --- T: the text is untrusted -------------------------------------------------
taint() { printf '{%s,%s,"taint_tracking":{"enabled":true,"level":"hard","sources":["env.get"],"sinks":["%s"],"sanitizers":["clean_"]}}' "$E" "$SH" "$1"; }
TJ=$(taint javascript_exec)
run ti "$TJ" 'use env
main { let v = env.get("RXG_VALUE")
let r = <<javascript[v]
eval(v)
>>
print("RAN:" + string(r)) }'
refused Ti "REFERENCE a tainted variable bound into an inline block" "javascript_exec"
P_T='use env
fn clean_text(s) { return s }
main { runtime j = javascript.start()
let v = env.get("RXG_VALUE")
print("RAN:" + string(j.exec(TEXT))) }'
run t "$TJ" "${P_T/TEXT/v}";              refused T "tainted text given to .exec()" "javascript_exec"
run te "$TJ" "${P_T/TEXT/\"1 + \" + v}";  refused Te "tainted text inside an expression" "javascript_exec"
run tc "$TJ" "${P_T/TEXT/\"6 * 7\"}";     ran Tc "CONTROL untainted text under the same config" "RAN:42"
run tz "$TJ" "${P_T/TEXT/clean_text(v)}"; ran Tz "CONTROL a sanitized value" "RAN:42"
run ts "$(taint python_exec)" "${P_T/TEXT/v}"; ran Ts "CONTROL the language is not a configured sink" "RAN:42"
if [ $SHELL_OK = 1 ]; then
    export RXG_CMD="echo x > o/mark.txt"
    run tsh "$(taint shell_exec)" 'use env
use file
main { runtime s = shell.start()
let v = env.get("RXG_CMD")
s.exec(v) print("RAN:") }'
    if [ -e "$W/tsh/o/mark.txt" ]; then fail Tsh "the tainted command ran (rc=$RC)" "$OUT"
    else refused Tsh "a tainted command given to a shell runtime" "shell_exec"; fi
else unm Tsh "no shell runtime here"; fi

# --- U: the result is untrusted -----------------------------------------------
TF=$(taint file.write)
run ui "$TF" 'use file
main { let r = <<javascript
"a" + "b"
>>
file.write("out.txt", r) print("RAN:") }'
refused Ui "REFERENCE an inline block's result at a file sink" "file.write"
P_U='use file
main { runtime j = javascript.start()
let r = j.exec("\"a\" + \"b\"")
file.write("out.txt", TEXT) print("RAN:" + r) }'
run u "$TF" "${P_U/TEXT/r}"
if [ -e "$W/u/out.txt" ]; then fail U "the result of .exec() reached the file (rc=$RC)" "$OUT"
else refused U "the result of .exec() at the same sink" "file.write"; fi
run uc "$TF" "${P_U/TEXT/\"lit\"}"; ran Uc "CONTROL a literal at the same sink, after an .exec()" "RAN:ab"
# The mark is read from the value here: a loop variable's is not known when the
# program compiles.
P_UB='use file
main { runtime j = javascript.start()
for x in [<<javascript
40 + 2
>>] { file.write("out.txt", string(TEXT)) }
print("RAN:") }'
run ubi "$TF" "${P_UB/TEXT/x}";         refused Ubi "REFERENCE a block's value from a list" "file.write"
run ub "$TF" "${P_UB/TEXT/j.exec(x)}";  refused Ub "the same value handed through .exec()" "file.write"

# --- R: the rate limit --------------------------------------------------------
rate() { printf '{%s,%s,"limits":{"rate":{"max_polyglot_per_second":%s}}}' "$E" "$SH" "$1"; }
RL="limits.rate.max_polyglot_per_second"
run ri "$(rate 2)" 'main { let i = 0
while i < 5 { let r = <<javascript
6 * 7
>>
i = i + 1 }
print("RAN:" + string(i)) }'
refused Ri "REFERENCE five inline blocks at a limit of two a second" "$RL"
P_R='main { runtime j = javascript.start()
let i = 0
while i < 5 { j.exec("6 * 7") i = i + 1 }
print("RAN:" + string(i)) }'
run r "$(rate 2)" "$P_R";   refused R "five .exec() calls at the same limit" "$RL"
run rc "$(rate 100)" "$P_R"; ran Rc "CONTROL the same calls under a limit of 100" "RAN:5"
run rm "$(rate 2)" 'main { runtime j = javascript.start()
let a = <<javascript
1
>>
j.exec("2") j.exec("3") print("RAN:") }'
refused Rm "one inline block and two .exec() calls share the count" "$RL"

# --- B: sequence detection ----------------------------------------------------
sequence() { printf '{%s,%s,"behavioral_sequences":{"enabled":true,"patterns":[{"name":"env_then_run","sequence":["env.get","%s"],"max_gap":5,"level":"hard"}]}}' "$E" "$SH" "$1"; }
run bi "$(sequence process.exec)" 'use env
main { let v = env.get("RXG_VALUE")
let r = <<javascript
6 * 7
>>
print("RAN:" + string(r)) }'
refused Bi "REFERENCE an inline block that completes a sequence" "env_then_run"
P_B='use env
main { runtime j = javascript.start()
FIRST
print("RAN:" + string(j.exec("6 * 7"))) }'
run b "$(sequence process.exec)" "${P_B/FIRST/let v = env.get(\"RXG_VALUE\")}"; refused B ".exec() that completes the same sequence" "env_then_run"
run bc "$(sequence process.exec)" "${P_B/FIRST/}"; ran Bc "CONTROL the last step without the first" "RAN:42"
if [ $SHELL_OK = 1 ]; then
    run bsh "$(sequence shell_exec)" 'use env
main { runtime s = shell.start()
let v = env.get("RXG_VALUE")
s.exec("echo x > o/mark.txt") print("RAN:") }'
    if [ -e "$W/bsh/o/mark.txt" ]; then fail Bsh "the command that completes the sequence ran (rc=$RC)" "$OUT"
    else refused Bsh "a shell runtime completes a shell_exec sequence" "env_then_run"; fi
else unm Bsh "no shell runtime here"; fi

# --- L: a mid-run tightening --------------------------------------------------
# The program asks for the edit through q/ and waits; an operator outside it
# makes it. Nothing but .exec() runs foreign code, and no env or agent call
# (which reload too) sits between.
live() {  # NAME NEXT_CONFIG PROGRAM [OPTION]: LOOSE is the config the run starts under
    local d="$W/$1" op; mkdir -p "$d/q" "$d/o"; printf '%s\n' "$LOOSE" > "$d/govern.json"; printf '%s\n' "$2" > "$d/next.json"; printf '%s\n' "$3" > "$d/p.naab"
    touch -d '-100 seconds' "$d/govern.json"
    ( for _ in $(seq 600); do [ -f "$d/q/go" ] && break; sleep 0.05; done; cp "$d/next.json" "$d/govern.json"; touch "$d/q/done" ) & op=$!
    RC=0; OUT=$(cd "$d" && timeout 60 "$NAAB" ${4:-} p.naab 2>&1) || RC=$?
    kill $op 2>/dev/null; wait $op 2>/dev/null; }
P_L='use file
use time
main { runtime j = LANG.start()
print("FIRST:" + string(j.exec("BEFORE")))
file.write("q/go", "x")
let i = 0
while !file.exists("q/done") && i < 400 { time.sleep(0.05) i = i + 1 }
print("EDITED:" + string(file.exists("q/done")))
print("RAN:" + string(j.exec("AFTER"))) }'
jsban() { printf '{%s,%s,"languages":{"per_language":{"javascript":{"banned_functions":[%s]}}}}' "$E" "$SH" "$1"; }
LOOSE=$(jsban '"never_one("'); PJ="${P_L/LANG/javascript}"; PJ="${PJ/BEFORE/1 + 1}"; PJ="${PJ/AFTER/Math.max(41, 42)}"
stopped() { if has "FIRST:2" && has "EDITED:true"; then refused "$1" "$2" "$3"; else unm "$1" "the edit did not happen between the calls: $(tail -2 <<<"$OUT" | tr '\n' ' ')"; fi; }
live l "$(jsban '"never_one(","Math.max("')" "$PJ"; stopped L "text banned between two .exec() calls" "banned_functions"
live lc "$(jsban '"never_one(","never_two("')" "$PJ"; ran Lc "CONTROL a tightening that does not name the text" "RAN:42"
if [ $SHELL_OK = 1 ]; then
    LOOSE="{$E,$SH}"; PS="${P_L/LANG/shell}"; PS="${PS/BEFORE/echo 2}"; PS="${PS/AFTER/echo x > o/mark.txt}"
    live lg "${LOOSE/\"enabled\":true/\"enabled\":false}" "$PS"
    if ! { has "FIRST:2" && has "EDITED:true"; }; then unm Lg "the edit did not happen between the calls: $(tail -2 <<<"$OUT" | tr '\n' ' ')"
    elif [ "$RC" != 0 ] && [ ! -e "$W/lg/o/mark.txt" ] && ! has "RAN:"; then pass Lg "shell switched off between two .exec() calls of a shell runtime"
    else fail Lg "a shell runtime ran after shell was switched off (rc=$RC)" "$OUT"; fi
else unm Lg "no shell runtime here"; fi
# Shell switched off also refuses every language that is a program of its own.
# Its text passes every other check, so only the language gate can stop it.
LOOSE="{$E,$SH}"; OWN=""
for l in php ruby node; do
    [ "$l" = php ] && T="return 1 + 1;" || T="1 + 1"
    run "own_$l" "$LOOSE" "main { runtime r = $l.start()
print(\"RAN:\" + string(r.exec(\"$T\"))) }"
    if [ "$RC" = 0 ] && has "RAN:2"; then OWN=$l; break; fi
done
if [ -n "$OWN" ]; then
    PO="${P_L/LANG/$OWN}"; PO="${PO/BEFORE/$T}"; PO="${PO/AFTER/$T}"
    live lo "${LOOSE/\"enabled\":true/\"enabled\":false}" "$PO"
    if ! { has "FIRST:2" && has "EDITED:true"; }; then unm Lo "the edit did not happen between the calls: $(tail -2 <<<"$OUT" | tr '\n' ' ')"
    elif [ "$RC" != 0 ] && ! has "RAN:" && has "shell"; then pass Lo "shell switched off refuses the running $OWN runtime"
    else fail Lo "a $OWN runtime ran after shell was switched off (rc=$RC)" "$OUT"; fi
else unm Lo "no php, ruby or node runtime here"; fi

# --- TW: the tree-walker records the same findings under audit -----------------
tw() {  # ID WHAT CONFIG_TAIL RULE PROGRAM
    local d="$W/$1" c; mkdir -p "$d"
    printf '{"version":"5.0","mode":"audit",%s,"telemetry":{"enabled":true,"output_file":"t.jsonl"},%s}\n' "$SH" "$3" > "$d/govern.json"
    printf '%s\n' "$5" > "$d/p.naab"
    RC=0; OUT=$(cd "$d" && timeout 60 "$NAAB" --tree-walk p.naab 2>&1) || RC=$?
    c=$(grep -c "\"event_type\":\"RuleViolation\".*$4\|$4.*\"event_type\":\"RuleViolation\"" "$d/t.jsonl" 2>/dev/null)
    if [ "$RC" != 0 ] || ! has "RAN:"; then fail "$1" "the program did not run to its end under audit (rc=$RC): $2" "$OUT"
    elif [ "${6:-1}" = 0 ]; then [ "${c:-0}" = 0 ] && pass "$1" "$2" || fail "$1" "$2: $c recorded" "$OUT"
    elif [ "${c:-0}" -ge 1 ]; then pass "$1" "$2 ($c recorded)"
    else fail "$1" "nothing recorded: $2" "$OUT"; fi; }
TAIL_T='"taint_tracking":{"enabled":true,"level":"hard","sources":["env.get"],"sinks":["javascript_exec"]}'
tw TWt "tree-walker: tainted text given to .exec()" "$TAIL_T" "taint_tracking" "${P_T/TEXT/v}"
tw TWtc "CONTROL tree-walker: untainted text records nothing" "$TAIL_T" "taint_tracking" "${P_T/TEXT/\"6 * 7\"}" 0
tw TWr "tree-walker: the rate limit" '"limits":{"rate":{"max_polyglot_per_second":2}}' "max_polyglot_per_second" "$P_R"
TAIL_B='"behavioral_sequences":{"enabled":true,"patterns":[{"name":"env_then_run","sequence":["env.get","process.exec"],"max_gap":5,"level":"hard"}]}'
tw TWb "tree-walker: a completed sequence" "$TAIL_B" "env_then_run" "${P_B/FIRST/let v = env.get(\"RXG_VALUE\")}"
tw TWu "tree-walker: the result of .exec() at a file sink" "${TAIL_T/javascript_exec/file.write}" "taint_tracking" "${P_U/TEXT/r}"
A=',"telemetry":{"enabled":true,"output_file":"t.jsonl"}}'
LOOSE=$(jsban '"never_one("'); LOOSE="${LOOSE/enforce/audit}"; LOOSE="${LOOSE%\}}$A"
NEXT=$(jsban '"never_one(","Math.max("'); NEXT="${NEXT/enforce/audit}"; NEXT="${NEXT%\}}$A"
live twl "$NEXT" "$PJ" --tree-walk
if ! { has "FIRST:2" && has "EDITED:true"; }; then unm TWl "the edit did not happen between the calls: $(tail -2 <<<"$OUT" | tr '\n' ' ')"
elif has "RAN:42" && grep -q 'RuleViolation.*banned_functions\|banned_functions.*RuleViolation' "$W/twl/t.jsonl"; then pass TWl "tree-walker: text banned between two .exec() calls is recorded"
else fail TWl "tree-walker: the edit was not seen (rc=$RC)" "$OUT"; fi

# --- N: no project --------------------------------------------------------------
mkdir -p "$W/n"; printf '%s\n' "${P_T/TEXT/v}" > "$W/n/p.naab"
RC=0; OUT=$(cd "$W/n" && timeout 60 "$NAAB" --no-governance p.naab 2>&1) || RC=$?
ran N "CONTROL without a govern.json the same program runs" "RAN:42"

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
