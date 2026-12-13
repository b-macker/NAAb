#!/usr/bin/env bash
# ============================================================
# The engine theme: defects on the default engine (the VM)
# ============================================================
# Records: docs/open-investigations.md (A8, A128, A198, A265, A294).
#
#   EN-01  A8    limits.call_depth above the VM's 1024 frames is applied at the
#                engine's ceiling: a 1500-deep call is a HARD refusal (exit 3)
#                a NAAb try cannot catch; it was a catchable "Stack overflow"
#                and the run went on. EN-01c a 500-deep call under the same
#                limit runs; EN-01d a limit below the ceiling refuses as before
#   EN-02  A294  a bound string holding Ruby interpolation (#{...}) reaches the
#                block as text, on the VM and the tree-walker; EN-02c a plain
#                string binds (needs ruby)
#   EN-03  A294  a bound string holding PHP interpolation ({$...}) reaches the
#                block as text on both engines; A128: the VM's PHP binding runs
#                at all (it was a parse error) (needs php)
#   EN-04  A294  codegen.run_with_args quotes the same way (needs ruby)
#   EN-05  A198  a must_produce refusal names the function's declaration line
#                and file (it was line 0, file ''); a behavioural contract's
#                pass is recorded under the part that ran (must_call), not
#                ".behavioral"
#   EN-07  A132  a call an operator's languages.per_language.naab.
#                banned_functions list names is refused at run (it was
#                lint-only); EN-07l lint agrees and no longer calls it
#                lint-only; EN-07c an unlisted call runs; EN-07b the same text
#                in a block body is left to the block's language
#   EN-06  A265  agent.pipeline stops at a stage whose reply output
#                admissibility held: the next stage is never sent it, and the
#                reply says where it stopped. EN-06c with the reply admitted,
#                both stages run (needs the agent stub)
#
# KILL TABLE (each mutant built and run 2026-12-12; each turned its arm red)
#   K1  checkCallDepth ignores the engine ceiling                -> EN-01
#   K2  quoteString leaves # unescaped for ruby                  -> EN-02, EN-04
#   K3  quoteString leaves $ unescaped for php                   -> EN-03
#   K4  the VM's php declarations skip injectPhpBindings         -> EN-03 (survived the
#       first version, whose block had no <?php opener of its own)
#   K5  runExecutionContracts finds no declaration line          -> EN-05 (passing 0
#       to checkMustProduce alone survives: the fallback location carries it)
#   K6  the behavioural contract records ".behavioral"           -> EN-05
#   K7  agentPipeline does not stop on a held reply              -> EN-06
#   K8  checkNaabSourceText does not call checkNaabBannedFunctions -> EN-07
#   K9  lint keeps the check lint-only                           -> EN-07l
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> ${3:0:400}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
T="$(mktemp -d "${TMPDIR:-/tmp}/naab_eth_XXXXXX")"
STUB_STARTED=0
cleanup() { [ "$STUB_STARTED" = 1 ] && stop_stub 2>/dev/null; [ -n "${ETH_KEEP:-}" ] || rm -rf "$T"; }
trap cleanup EXIT

run() {  # DIR ENGINE PROGRAM [args...] -> OUT RC
    local d="$1" eng="$2" p="$3"; shift 3
    local a=(run); [ "$eng" = tw ] && a+=(--tree-walk)
    OUT="$(cd "$d" && timeout 60 "$NAAB" "${a[@]}" "$@" "$p" 2>&1)"; RC=$?
}
gov() {  # DIR MODE EXTRA_JSON
    mkdir -p "$1"
    printf '{"version":"3.0","mode":"%s","security":{"sandbox_level":"elevated"}%s}\n' "$2" "${3:-}" > "$1/govern.json"
}

echo "=== A8: limits.call_depth above the VM's frame ceiling ==="
deep() {  # DEPTH -> program
    cat <<EOF
fn down(n) {
  if n <= 0 { return 0 }
  return 1 + down(n - 1)
}
main {
  try {
    print("DEPTH=" + string(down($1)))
  } catch (e) {
    print("CAUGHT")
  }
  print("AFTER")
}
EOF
}
D="$T/a8"; gov "$D" enforce ',"limits":{"call_depth":2000}'
deep 1500 > "$D/deep.naab"; deep 500 > "$D/shallow.naab"
run "$D" vm deep.naab
if [ "$RC" = 3 ] && grep -q "exceeds the engine's limit of 1024" <<<"$OUT" && ! grep -qE 'CAUGHT|AFTER' <<<"$OUT"; then
    pass EN-01 "a 1500-deep call under call_depth 2000 is a HARD refusal at the engine's ceiling, not a catchable overflow (A8)"
else fail EN-01 "the configured limit above 1024 was not applied" "rc=$RC ${OUT:0:300}"; fi
run "$D" vm shallow.naab
if [ "$RC" = 0 ] && grep -q '^DEPTH=500$' <<<"$OUT"; then
    pass EN-01c "a 500-deep call under the same limit runs"
else fail EN-01c "CONTROL: a call within both limits was refused" "rc=$RC ${OUT:0:200}"; fi
D2="$T/a8b"; gov "$D2" enforce ',"limits":{"call_depth":100}'
deep 500 > "$D2/p.naab"; run "$D2" vm p.naab
if [ "$RC" = 3 ] && grep -q 'limits.call_depth' <<<"$OUT" && ! grep -q CAUGHT <<<"$OUT"; then
    pass EN-01d "a limit below the ceiling refuses as before"
else fail EN-01d "CONTROL: call_depth 100 did not refuse a 500-deep call" "rc=$RC ${OUT:0:200}"; fi

echo "=== A294 / A128: a bound string is text in the block ==="
have() { command -v "$1" >/dev/null 2>&1; }
# Each block's value is printed by NAAb; the bound text must come back unchanged.
if have ruby; then
    D="$T/ruby"; gov "$D" audit
    cat > "$D/p.naab" <<'EOF'
main {
  let s = "x#{6*7}y"
  let p = "plain"
  let a = <<ruby[s]
s
>>
  let b = <<ruby[p]
p
>>
  print("RUBY=" + string(a) + "|" + string(b))
}
EOF
    run "$D" vm p.naab; vm_out="$OUT"; run "$D" tw p.naab; tw_out="$OUT"
    if grep -q '|plain$' <<<"$vm_out" && grep -q '|plain$' <<<"$tw_out"; then
        pass EN-02c "a plain string binds on both engines"
        if grep -q '^RUBY=x#{6\*7}y|' <<<"$vm_out" && grep -q '^RUBY=x#{6\*7}y|' <<<"$tw_out"; then
            pass EN-02 "Ruby interpolation in a bound string stays text on both engines (A294)"
        else fail EN-02 "a bound string was interpolated by Ruby" "vm=$(grep RUBY <<<"$vm_out") tw=$(grep RUBY <<<"$tw_out")"; fi
    else fail EN-02c "CONTROL: a plain string did not bind" "vm=${vm_out:0:200} tw=${tw_out:0:200}"; fi
    printf 'use codegen\nmain {\n  let r = codegen.run_with_args("ruby", "puts s", {"s": "x#{6*7}y"})\n  print("CG=" + string(r))\n}\n' > "$D/cg.naab"
    printf '{"version":"3.0","mode":"audit","security":{"sandbox_level":"elevated"},"codegen":{"enabled":true,"allowed_languages":["ruby"]}}\n' > "$D/govern.json"
    run "$D" vm cg.naab
    if grep -q 'x#{6\*7}y' <<<"$OUT"; then
        pass EN-04 "codegen.run_with_args binds the string as text (A294)"
    elif grep -q 'x42y' <<<"$OUT"; then
        fail EN-04 "codegen.run_with_args let Ruby interpolate a bound string" "$(grep -m1 CG <<<"$OUT")"
    else unm EN-04 "codegen did not run ruby here: ${OUT:0:200}"; fi
else unm EN-02 "no ruby"; unm EN-04 "no ruby"; fi

if have php; then
    D="$T/php"; gov "$D" audit
    cat > "$D/p.naab" <<'EOF'
main {
  let c = "strtoupper"
  let s = "[{$c('hi')}]"
  let a = <<php[c, s]
echo $s;
>>
  print("PHP=" + string(a))
  let b = <<php[s]
<?php
echo "T:" . $s;
>>
  print("PHPTAG=" + string(b))
}
EOF
    run "$D" vm p.naab; vm_out="$OUT"; run "$D" tw p.naab; tw_out="$OUT"
    # The second block starts with its own <?php opener: the declarations must
    # go after it (with no opener the executor adds one in front of them, so
    # only this block shows where they were put; mutant K4).
    if grep -qF "PHP=[{\$c('hi')}]" <<<"$vm_out" && grep -qF "PHP=[{\$c('hi')}]" <<<"$tw_out" \
       && grep -qF "PHPTAG=T:[{\$c('hi')}]" <<<"$vm_out" && grep -qF "PHPTAG=T:[{\$c('hi')}]" <<<"$tw_out"; then
        pass EN-03 "PHP interpolation in a bound string stays text on both engines, with and without an opener, and the VM's PHP binding runs (A294, A128)"
    else fail EN-03 "a bound PHP string was evaluated, or the binding failed" "vm=$(grep -E 'PHP=|PHPTAG=|Parse error' <<<"$vm_out" | head -3) tw=$(grep -E 'PHP=|PHPTAG=' <<<"$tw_out")"; fi
else unm EN-03 "no php"; fi

echo "=== A198: what a contract record says it checked ==="
D="$T/a198"; gov "$D" audit ',"contracts":{"level":"hard","functions":{"square":{"must_produce":[{"args":[3],"expect":10}]},"wrap":{"must_call":["helper"]}}}'
cat > "$D/p.naab" <<'EOF'
fn helper(x) {
  return x + 1
}

fn wrap(x) {
  return helper(x)
}

fn square(x) {
  return x * x
}
main {
  print("S=" + string(square(3)) + " W=" + string(wrap(1)))
}
EOF
rm -f "$D/r.json"; run "$D" vm p.naab --governance-report r.json
read -r mp_line mp_file mc_names < <(python3 -c "import json,sys
d=json.load(sys.stdin.buffer)
rs=d.get('results',[])
mp=[r for r in rs if r.get('rule','').startswith('contracts.square.must_produce')]
mc=sorted(set(r.get('rule','') for r in rs if r.get('rule','').startswith('contracts.wrap.')))
out=' '.join([str(mp[0].get('line')) if mp else 'NONE', 'file' if mp and mp[0].get('file') else 'nofile', ','.join(mc) or 'NONE'])
sys.stdout.buffer.write((out + chr(10)).encode())" < "$D/r.json" 2>/dev/null || echo "NOREPORT x x")
if [ "$mp_line" = 9 ] && [ "$mp_file" = file ]; then
    pass EN-05 "a must_produce refusal names the declaration's line (9) and file (A198)"
else fail EN-05 "the must_produce record does not name the declaration" "line=$mp_line $mp_file rc=$RC"; fi
if [[ ",$mc_names," == *",contracts.wrap.must_call,"* ]] && [[ "$mc_names" != *behavioral* ]]; then
    pass EN-05b "the behavioural contract's pass is recorded as the part that ran (contracts.wrap.must_call)"
else fail EN-05b "the contract pass is not recorded under the part that ran" "rules=$mc_names"; fi

echo "=== A265: agent.pipeline and a held reply ==="
# The stub does not run on Windows (tests/helpers/stub_platform.sh says why);
# the rest of this suite does, so only this arm is skipped there.
stub_ok=1
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) stub_ok=0 ;; esac
[ -n "${WINDIR:-}" ] && stub_ok=0
if [ "$stub_ok" = 0 ]; then
    unm EN-06 "the agent stub cannot run on this platform"
else
    source "$SCRIPT_DIR/../helpers/stub_launch.sh"
    FX='{"responses": [{"content": "first stage answer about the migration", "output_tokens": 30}, {"content": "second stage answer", "output_tokens": 20}]}'
    pipe() {  # ID ON_UNDETERMINED -> OUT, REQS
        local d="$T/$1"; mkdir -p "$d"; printf '%s' "$FX" > "$d/fx.json"
        start_stub "$d/fx.json" "$d" || { OUT="nostub"; REQS=x; return; }
        STUB_STARTED=1
        cat > "$d/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "behavioral_sequences": {"enabled": true},
 "context_drift": {"enabled": true, "level": "advisory", "check_interval_turns": 1},
 "telemetry": {"enabled": true, "output_file": "tele.jsonl"},
 "circuit_breaker": {"enabled": true, "output_admissibility": {"enabled": true, "action": "quarantine", "on_undetermined": "$2"}},
 "agents": {
   "a1": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:$STUB_PORT",
          "api_key_env": "FAKE_EN_KEY", "max_tokens": 100, "max_turns": 20, "system_prompt": "You review migrations"},
   "a2": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:$STUB_PORT",
          "api_key_env": "FAKE_EN_KEY", "max_tokens": 100, "max_turns": 20, "system_prompt": "You summarise reviews"}}}
EOF
        cat > "$d/p.naab" <<'EOF'
use agent
main {
  let h1 = agent.create("a1")
  let h2 = agent.create("a2")
  let r = agent.pipeline([h1, h2], "review migration 42")
  print("CONTENT=" + string(r.get("content")))
  print("STOPPED=" + string(r.get("pipeline_stopped")))
}
EOF
        OUT="$(cd "$d" && FAKE_EN_KEY=k timeout 60 "$NAAB" p.naab 2>&1)"
        stop_stub; STUB_STARTED=0
        REQS=$(ls "$d"/req_*.json 2>/dev/null | wc -l | tr -d ' ')
        EVALS=$(grep -c '"OUTPUT_ADMISSIBILITY_EVAL"' "$d/tele.jsonl" 2>/dev/null || echo 0)
    }
    pipe pq quarantine; q_out="$OUT"; q_reqs="$REQS"
    pipe pp pass; p_out="$OUT"; p_reqs="$REQS"; p_evals="$EVALS"
    # The control must show the gate EVALUATED each reply: with the circuit
    # breaker off it never runs, and both stages run for that reason (the first
    # version of this arm passed that way).
    if [ "$p_reqs" = 2 ] && [ "${p_evals:-0}" -ge 2 ] && grep -q '^CONTENT=second stage answer' <<<"$p_out" \
       && grep -q '^STOPPED=null' <<<"$p_out"; then
        pass EN-06c "with the reply admitted (the gate evaluated $p_evals replies), both stages run"
    else fail EN-06c "CONTROL: an admitted pipeline did not run both stages, or the gate never evaluated" "reqs=$p_reqs evals=$p_evals ${p_out:0:300}"; fi
    if [ "$q_reqs" = 1 ] && grep -q '^CONTENT=first stage answer' <<<"$q_out" && grep -q '^STOPPED=.*stage' <<<"$q_out" \
       && grep -q 'agent.pipeline stopped after stage 1 of 2' <<<"$q_out"; then
        pass EN-06 "a held reply ends the pipeline: the next stage is never sent it, and the reply says where it stopped (A265)"
    else fail EN-06 "a held reply was passed to the next stage" "reqs=$q_reqs $(grep -E "^(CONTENT|STOPPED)=|pipeline stopped" <<<"$q_out" | tr "\n" " ")"; fi
fi

echo "=== A132: an operator's banned_functions list for NAAb, at run ==="
D="$T/a132"; mkdir -p "$D"
ban() {  # LIST_JSON
    printf '{"version":"3.0","mode":"enforce","security":{"sandbox_level":"elevated"},"languages":{"per_language":{"naab":{"banned_functions":%s}}}}\n' "$1" > "$D/govern.json"
}
printf 'fn wipe_all(x) {\n  return x\n}\nmain {\n  print("R=" + string(wipe_all(1)))\n}\n' > "$D/call.naab"
printf 'main {\n  let v = <<javascript\n"wipe_all(" + "1)"\n>>\n  print("B=" + string(v))\n}\n' > "$D/block.naab"
ban '["wipe_all("]'; run "$D" vm call.naab
if [ "$RC" = 3 ] && grep -q 'Banned function in naab block: "wipe_all("' <<<"$OUT" && ! grep -q '^R=' <<<"$OUT"; then
    pass EN-07 "a call the naab banned_functions list names is refused at run (A132)"
else fail EN-07 "the run did not apply the naab banned_functions list" "rc=$RC ${OUT:0:300}"; fi
GOV="$(dirname "$NAAB")/naab-gov"
if [ -x "$GOV" ]; then
    lint_out="$(cd "$D" && "$GOV" lint call.naab 2>&1)"; lint_rc=$?
    if [ "$lint_rc" = 3 ] && grep -q 'wipe_all(' <<<"$lint_out" && ! grep -q 'not enforced when the program runs' <<<"$lint_out"; then
        pass EN-07l "naab-gov lint refuses it too, and no longer labels the check lint-only"
    else fail EN-07l "lint and the run disagree, or lint still calls the check lint-only" "rc=$lint_rc ${lint_out:0:300}"; fi
else unm EN-07l "naab-gov not built"; fi
ban '["other_fn("]'; run "$D" vm call.naab
if [ "$RC" = 0 ] && grep -q '^R=1$' <<<"$OUT"; then
    pass EN-07c "a call the list does not name runs"
else fail EN-07c "CONTROL: an unlisted call was refused" "rc=$RC ${OUT:0:200}"; fi
ban '["wipe_all("]'; run "$D" vm block.naab
if ! grep -q '^B=' <<<"$OUT" && ! grep -q 'Banned function' <<<"$OUT"; then
    unm EN-07b "the javascript block did not run here: ${OUT:0:200}"
elif [ "$RC" = 0 ] && grep -q '^B=wipe_all(1)$' <<<"$OUT"; then
    pass EN-07b "the name inside a polyglot block's body is left to that block's language"
else fail EN-07b "the naab list refused text inside a block body" "rc=$RC ${OUT:0:200}"; fi

echo
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
