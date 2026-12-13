#!/usr/bin/env bash
# ============================================================
# test_polyglot_taint_gov006.sh -- a polyglot block's result is tainted
# (V-GOV-006), and taint tracking refuses it at a sink (A258).
#
# V-GOV-006: under active governance every value a polyglot block returns is
# tainted, whether or not its input was, because the marshalling layer cannot
# carry taint across the language boundary (vm.cpp, "V-GOV-006"). The sink a
# shell block's bound variables reach is `shell_exec` (taint_rule.h,
# polyglotSinkType()).
#
# What this suite used to measure (A258, found 2026-12-04): its config was
# {"mode": "enforce", "sinks": ["shell_exec"]} -- no taint_tracking section, a
# top-level `sinks` key the loader warns is unknown -- and no sandbox level,
# so enforce raised the sandbox to `standard`, which refuses the shell block
# before any sink is reached. T1 passed on the sandbox's refusal, and T3
# tested that --no-governance disables taint, which it has not done since
# #244 (A78). Rewritten in Bundle 24 PR 6: an elevated sandbox, taint configured
# where the loader reads it, and every refusal beside a run that reaches the
# same block and runs it.
#
# The taint here comes from V-GOV-006 alone: the configured sources name
# nothing the programs call.
#
# ARMS
#   G-00   CONTROL: a NAAb literal bound into the shell block runs it (the
#          sandbox, the language gate and the sink admit a clean value)
#   G-01   a python block's result bound into a shell block is refused at the
#          shell_exec sink, with a taint refusal, exit 3, and the shell block
#          did not run
#   G-01c  CONTROL: the same program under a config whose sinks do not list
#          shell_exec runs the shell block with the python value
#   G-02   a polyglot result used where no sink is (io.write) is printed
#   G-03   --no-governance does not switch taint off for a discovered config
#          (A78): G-01's program is still refused
#   G-04   the block's input does not matter: a python block that binds a
#          clean NAAb literal still returns a tainted value
# Kill table (each mutant built on master b04b6fe9's tree, this suite and the
# old one run; observed 2026-12-07):
#   T2  the VM skips the taint check of a block's bound variables
#       -> G-01 G-03 G-04 FAIL, every control passes; the old suite passed
#          (1 pass, 2 skips) -- it could not fail on this
#   T1  the runtime V-GOV-006 mark removed at the inline-block site
#       -> survives: the compile-time rule (taint_rule.h: a polyglot block is
#          tainted) marks a value declared from a block at its declaration, so
#          on this route the runtime mark is not the only carrier
# On the unchanged master and branch builds all six arms pass: A258 was the
# suite, not the engine.
# ============================================================
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
NAAB="${NAAB_BIN:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "  FAIL [G-pre] naab-lang not built at $NAAB"; exit 1; }
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_gov006_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT

echo "=== V-GOV-006: a polyglot result is tainted, and refused at shell_exec ==="

# cfg DIR SINKS_JSON: enforce, elevated, shell on, python and shell allowed,
# taint at hard with the given sinks. out/ holds the markers (a directory
# holding govern.json gets no create right under Landlock, decision 3).
cfg() {
    mkdir -p "$1/out"
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "enforce",
 "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}},
 "languages": {"allowed": ["python", "shell"]},
 "taint_tracking": {"enabled": true, "level": "hard",
                    "sources": ["env.get"], "sinks": $2, "sanitizers": []}}
EOF
}
# prog FILE VALUE_EXPR: binds VALUE_EXPR's result into a shell block that
# writes out/shell_ran.
prog() {
    cat > "$1" <<EOF
main {
  let v = $2
  let r = <<shell[v]
printf '%s' "\$v" > out/shell_ran
echo "SHELL-RAN"
>>
  print("RESULT " + r)
}
EOF
}
PYVAL='<<python
"from-python"
>>'
PYBOUND='<<python[seed]
seed + "-py"
>>'
taint_refused() { grep -qiE "taint_tracking\.sink_violation|taint tracking violation" <<<"$OUT"; }
run() { rm -f "$1/out/shell_ran"; OUT=$(cd "$1" && timeout 60 "$NAAB" "${@:2}" 2>&1); RC=$?; }

D="$W/sink"; cfg "$D" '["shell_exec"]'
prog "$D/clean.naab" '"from-naab"'
run "$D" clean.naab
if [ "$RC" -eq 0 ] && grep -qF "RESULT SHELL-RAN" <<<"$OUT" && [ -e "$D/out/shell_ran" ]; then
    ok "G-00" "CONTROL: a clean NAAb value bound into the shell block runs it"
    CONTROL_OK=1
else
    unm "G-00" "the shell block does not run here with a clean value (rc=$RC); no arm below is measurable"
    printf '%s\n' "$OUT" | head -6 | sed 's/^/       -> /'
    CONTROL_OK=0
fi

if [ "$CONTROL_OK" = 1 ]; then
    prog "$D/py.naab" "$PYVAL"
    run "$D" py.naab
    if [ "$RC" -eq 3 ] && taint_refused && [ ! -e "$D/out/shell_ran" ]; then
        ok "G-01" "a python block's result bound into a shell block is refused at shell_exec (exit 3, the shell block did not run)"
    else bad "G-01" "the python result reached the shell block (rc=$RC, ran=$([ -e "$D/out/shell_ran" ] && echo yes || echo no))" "$OUT"; fi

    D2="$W/nosink"; cfg "$D2" '["file.write"]'
    prog "$D2/py.naab" "$PYVAL"
    run "$D2" py.naab
    if [ "$RC" -eq 0 ] && grep -qF "RESULT SHELL-RAN" <<<"$OUT" && [ "$(cat "$D2/out/shell_ran" 2>/dev/null)" = "from-python" ]; then
        ok "G-01c" "CONTROL: without shell_exec among the sinks the shell block runs with the python value"
    else bad "G-01c" "CONTROL: the shell block did not run with shell_exec not a sink (rc=$RC)" "$OUT"; fi

    cat > "$D/write.naab" <<'EOF'
use io
main {
  let r = <<python
"py-to-io"
>>
  io.write("WROTE " + r + "\n")
}
EOF
    OUT=$(cd "$D" && timeout 60 "$NAAB" write.naab 2>&1); RC=$?
    if [ "$RC" -eq 0 ] && grep -qF "WROTE py-to-io" <<<"$OUT" && ! taint_refused; then
        ok "G-02" "a polyglot result used where no sink is (io.write) is printed"
    else bad "G-02" "io.write of a polyglot result was refused or did not print (rc=$RC)" "$OUT"; fi

    run "$D" --no-governance py.naab
    if [ "$RC" -eq 3 ] && taint_refused && [ ! -e "$D/out/shell_ran" ]; then
        ok "G-03" "--no-governance does not switch taint off for a discovered govern.json (A78)"
    else bad "G-03" "--no-governance let the python result reach the shell block (rc=$RC)" "$OUT"; fi

    cat > "$D/bound.naab" <<EOF
main {
  let seed = "clean"
  let v = $PYBOUND
  let r = <<shell[v]
printf '%s' "\$v" > out/shell_ran
echo "SHELL-RAN"
>>
  print("RESULT " + r)
}
EOF
    run "$D" bound.naab
    if [ "$RC" -eq 3 ] && taint_refused && [ ! -e "$D/out/shell_ran" ]; then
        ok "G-04" "a python block given only a clean NAAb literal still returns a tainted value (refused at shell_exec)"
    else bad "G-04" "the result of a block given clean input was not tainted (rc=$RC)" "$OUT"; fi
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
