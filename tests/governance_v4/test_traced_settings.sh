#!/usr/bin/env bash
# test_traced_settings.sh -- settings parsed into a field no check read (A321)
#
# Setting liveness (A167) re-swept, and each loader field traced to a reader
# rather than each key name grepped: 34 template settings (and 6 more a shared
# field name or a display-only reader hid from that trace) were parsed, named
# by the ratchet or by `naab-lang init` (which the name-based sweeps read as
# consumers), and read by no check. By the step-3 rule (docs/settings-liveness.md),
# three have a clear meaning and a check to carry it, and are wired here; fourteen
# ask for a refusal nothing provides and are warned at load
# (test_no_effect_settings.sh NE-01/NE-02 read them from the baseline's WARNED
# group); the rest left the template and init quietly.
#
#   TS-01  code_quality.no_placeholders.custom_markers: a custom marker in a
#          function is refused like a built-in one; TS-01c CONTROL: the same
#          program without the setting runs.
#   TS-02  a marker with regex metacharacters is literal text: "WID(GET)"
#          refuses "WID(GET)"; TS-02c: it does NOT refuse "WIDGET", which the
#          marker read as a pattern would match.
#   TS-03  custom markers only ADD: TODO is still refused when the list is set
#          (TS-03c, the same program, refused without it too).
#   TS-04  code_quality.no_mock_data.function_prefixes: a block defining
#          gen_bogus_rows() is refused; TS-04c CONTROL: without the setting it
#          runs (UNMEASURABLE where the platform cannot run the block).
#   TS-05  neither template copy nor any init preset writes a key the trace
#          moved out (the WARNED keys are NE-04's). Each file must show a key
#          it holds ("mode"), or the probe cannot judge and the arm fails.
#   TS-06  languages.per_language.shell.banned_commands (init writes "rm -rf /",
#          "mkfs", "dd if=/dev/zero" for every project; no check read it): a
#          shell block running a banned command is refused before it runs;
#          TS-06c CONTROL: the same block runs without the setting, and a
#          command that only starts with the entry ("echo stop_here_later"
#          for "echo stop_here") runs with it -- the literal matcher's rule.
#
# KILL TABLE (2026-12-17, observed). Source mutants, run by hand:
#   K1 checkPlaceholders() searches the built-in table only (master) -> TS-01, TS-02
#   K2 custom markers inserted unescaped                             -> TS-02, TS-02c
#   K3 custom markers replace the built-in table                     -> TS-03
#   K4 checkMockData() reads variable_prefixes only (master)         -> TS-04
#   K5 checkBannedFunctions() reads banned_functions only (master)   -> TS-06
#   H1 (harness) the TS-05 probe cannot read its files              -> TS-05 (its control)
#   H2 a moved-out key written back into govern-template.json        -> TS-05
#   (H1, H2 observed 2026-12-18 on a copy of this suite; the first version of
#   TS-05 passed H1: a probe that read nothing found nothing.)
# The setting removed as the config loads, on a test build of this change
# (NAAB=<build>/naab-lang NAAB_DROP_SETTING=<setting>), observed 2026-12-18;
# with no removal the suite passes there (11 of 11):
#   code_quality.no_placeholders.custom_markers ........ TS-01, TS-02
#   code_quality.no_mock_data.function_prefixes ........ TS-04
#   languages.per_language.*.banned_commands ........... TS-06
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
PASS=0; FAIL=0; SKIP=0
pass(){ PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail(){ FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
skip(){ SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_traced.XXXXXX")"
trap 'rm -rf "$W"' EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }

BASE='"version":"4.0","mode":"enforce","security":{"sandbox_level":"elevated"}'
run() {  # DIR CODE_QUALITY_JSON PROGRAM -> OUT RC
    mkdir -p "$1"
    printf '{%s,"code_quality":%s}\n' "$BASE" "$2" > "$1/govern.json"
    printf '%s\n' "$3" > "$1/p.naab"
    OUT="$(cd "$1" && timeout 60 "$NAAB" run p.naab 2>&1)"; RC=$?
}
prog() {  # MARKER_TEXT -> a program whose function carries it in a comment
    printf 'fn f(x) {\n    // %s finish this later\n    return x + 1\n}\nmain {\n    print("RAN " + string(f(2)))\n}\n' "$1"
}

echo "=== settings parsed into a field no check read (A321) ==="

# --- TS-01 ---------------------------------------------------------------
run "$W/t01c" '{"no_placeholders":{"enabled":true,"level":"hard"}}' "$(prog WIDGETFIXME)"
c_ok=0; [ "$RC" = 0 ] && grep -q 'RAN 3' <<<"$OUT" && c_ok=1
run "$W/t01" '{"no_placeholders":{"enabled":true,"level":"hard","custom_markers":["WIDGETFIXME"]}}' "$(prog WIDGETFIXME)"
if [ "$c_ok" = 1 ]; then
    pass TS-01c "CONTROL: without custom_markers the program runs"
    if [ "$RC" = 3 ] && grep -q 'Placeholder "WIDGETFIXME" found' <<<"$OUT" && ! grep -q 'RAN 3' <<<"$OUT"; then
        pass TS-01 "a custom marker is refused like a built-in one (exit 3)"
    else fail TS-01 "the custom marker was not refused" "rc=$RC: $(grep -m1 -i 'error\|PASS' <<<"$OUT")"; fi
else
    fail TS-01c "CONTROL: the program should run without the setting" "rc=$RC: $(head -c 200 <<<"$OUT")"
fi

# --- TS-02: literal text -------------------------------------------------
run "$W/t02" '{"no_placeholders":{"enabled":true,"level":"hard","custom_markers":["WID(GET)"]}}' "$(prog 'WID(GET)')"
t02_rc=$RC; t02_out="$OUT"
run "$W/t02c" '{"no_placeholders":{"enabled":true,"level":"hard","custom_markers":["WID(GET)"]}}' "$(prog 'WIDGET')"
if [ "$t02_rc" = 3 ] && grep -q 'Placeholder "WID(GET)" found' <<<"$t02_out"; then
    pass TS-02 "a marker with metacharacters is matched as the text written"
else fail TS-02 "\"WID(GET)\" was not refused as written" "rc=$t02_rc: $(grep -m1 -i 'error' <<<"$t02_out")"; fi
if [ "$RC" = 0 ] && grep -q 'RAN 3' <<<"$OUT"; then
    pass TS-02c "the marker is not read as a pattern (\"WIDGET\" runs)"
else fail TS-02c "the marker matched text it does not spell" "rc=$RC: $(grep -m1 -i 'error' <<<"$OUT")"; fi

# --- TS-03: only adds ----------------------------------------------------
run "$W/t03c" '{"no_placeholders":{"enabled":true,"level":"hard"}}' "$(prog TODO)"
c_rc=$RC
run "$W/t03" '{"no_placeholders":{"enabled":true,"level":"hard","custom_markers":["WIDGETFIXME"]}}' "$(prog TODO)"
if [ "$c_rc" = 3 ] && [ "$RC" = 3 ] && grep -q 'Placeholder "TODO" found' <<<"$OUT"; then
    pass TS-03 "the built-in markers still apply when custom_markers is set (TS-03c refused too)"
else fail TS-03 "TODO should be refused with and without custom markers" "control rc=$c_rc, with list rc=$RC"; fi

# --- TS-04: function_prefixes --------------------------------------------
MOCK='main {
    let n = <<python
def gen_bogus_rows():
    return [1, 2, 3]
len(gen_bogus_rows())
>>
    print("RAN " + string(n))
}'
run "$W/t04c" '{"no_mock_data":{"enabled":true,"level":"hard","variable_prefixes":["mock_"]}}' "$MOCK"
if [ "$RC" = 0 ] && grep -q 'RAN 3' <<<"$OUT"; then
    pass TS-04c "CONTROL: without function_prefixes the block runs"
    run "$W/t04" '{"no_mock_data":{"enabled":true,"level":"hard","variable_prefixes":["mock_"],"function_prefixes":["gen_bogus_"]}}' "$MOCK"
    if [ "$RC" = 3 ] && grep -q 'Mock data variable: "gen_bogus_rows"' <<<"$OUT" && ! grep -q 'RAN 3' <<<"$OUT"; then
        pass TS-04 "a function named with a configured prefix is refused (exit 3)"
    else fail TS-04 "function_prefixes did not reach the mock-data check" "rc=$RC: $(grep -m1 -i 'error\|PASS' <<<"$OUT")"; fi
else
    skip TS-04c "the python block does not run here (rc=$RC: $(head -c 160 <<<"$OUT" | tr '\n' ' '))"
    skip TS-04 "no control"
fi

# --- TS-06: banned_commands ----------------------------------------------
shblock() {  # COMMAND -> a program running it in a shell block
    printf 'main {\n    let r = <<sh\n%s\n>>\n    print("RAN " + r)\n}\n' "$1"
}
run "$W/t06c" '{}' "$(shblock 'echo stop_here')"
if [ "$RC" = 0 ] && grep -q 'RAN stop_here' <<<"$OUT"; then
    pass TS-06c "CONTROL: without banned_commands the shell block runs"
    run_lang() {  # DIR LANGUAGES_JSON PROGRAM
        mkdir -p "$1"
        printf '{%s,"languages":%s}\n' "$BASE" "$2" > "$1/govern.json"
        printf '%s\n' "$3" > "$1/p.naab"
        OUT="$(cd "$1" && timeout 60 "$NAAB" run p.naab 2>&1)"; RC=$?
    }
    BC='{"per_language":{"shell":{"banned_commands":["echo stop_here"]}}}'
    run_lang "$W/t06" "$BC" "$(shblock 'echo stop_here')"
    s_rc=$RC; s_out="$OUT"
    run_lang "$W/t06b" "$BC" "$(shblock 'echo stop_here_later')"
    if [ "$s_rc" = 3 ] && grep -q 'Banned command in shell block: "echo stop_here"' <<<"$s_out" && ! grep -q 'RAN stop_here' <<<"$s_out"; then
        pass TS-06 "a shell block running a banned command is refused before it runs (exit 3)"
    else fail TS-06 "banned_commands did not refuse the block" "rc=$s_rc: $(grep -m1 -i 'error' <<<"$s_out")"; fi
    if [ "$RC" = 0 ] && grep -q 'RAN stop_here_later' <<<"$OUT"; then
        pass TS-06b "a command that only starts with the entry runs (an entry with a space ends at whitespace)"
    else fail TS-06b "the entry matched a longer command" "rc=$RC: $(grep -m1 -i 'error' <<<"$OUT")"; fi
else
    skip TS-06c "a shell block does not run here (rc=$RC: $(head -c 160 <<<"$OUT" | tr '\n' ' '))"
    skip TS-06 "no control"; skip TS-06b "no control"
fi

# --- TS-05: moved-out keys are written nowhere ---------------------------
# One probe for every file: it writes HAS_CONTROL when the file holds
# "mode" (every template copy and every init preset writes it) and one line
# per moved-out key present. A probe that cannot read a file writes neither,
# and nothing found would read as a pass, so each file must show its control.
# Answers are written as bytes (no CRLF from print() on Windows).
A321="$(tr -d '\r' < "$REPO/tests/governance_v4/template_coverage_baseline.txt" | grep -A60 '^# A321 (2026-12-17, the step-3 rule applied): parsed into a field no check$' | sed -n '2,200p' | grep -v '^#' | sed '/^$/q' | grep .)"
n=$(grep -c . <<<"$A321")
probe() {  # LABEL FILE -> HAS_CONTROL and "LABEL: key" lines
    python3 -I - "$1" "$2" "$A321" <<'PY'
import json, sys
label, path, keys = sys.argv[1], sys.argv[2], sys.argv[3].split()
def has(o, parts):
    if not parts: return True
    if not isinstance(o, dict): return False
    p = parts[0]
    if p.startswith("<"):
        return any(has(v, parts[1:]) for k, v in o.items() if not k.startswith("_"))
    return p in o and has(o[p], parts[1:])
t = json.load(open(path, "rb"))
out = []
if "mode" in t: out.append("HAS_CONTROL")
out += [label + ": " + k for k in keys if has(t, k.split("."))]
sys.stdout.buffer.write(("\n".join(out) + "\n").encode("ascii", "replace"))
PY
}
present=""; probed=0; controls=0
check_file() {  # LABEL FILE
    local r; r="$(probe "$1" "$2")"
    probed=$((probed+1))
    grep -qx HAS_CONTROL <<<"$r" && controls=$((controls+1))
    present="$present$(grep -vx HAS_CONTROL <<<"$r" | grep .)"
}
check_file govern-template.json "$REPO/govern-template.json"
check_file docs/govern-template.json "$REPO/docs/govern-template.json"
inits=""
for preset in relaxed standard strict paranoid; do
    d="$W/init_$preset"; mkdir -p "$d"
    ( cd "$d" && "$NAAB" init --governance-preset "$preset" --governance </dev/null >/dev/null 2>&1 )
    [ -f "$d/govern.json" ] || continue
    inits="$inits $preset"
    check_file "init $preset" "$d/govern.json"
done
if [ "$n" -lt 20 ]; then
    fail TS-05 "the A321 group of the baseline was not read (got $n keys)"
elif [ -z "$inits" ]; then
    fail TS-05 "no init preset wrote a govern.json -- the probe cannot judge init"
elif [ "$controls" != "$probed" ]; then
    fail TS-05 "CONTROL: the probe read $controls of $probed files (each holds \"mode\") -- it cannot judge"
elif [ -z "$present" ]; then
    pass TS-05 "none of the $n moved-out keys is in either template copy or in init ($inits ); the probe read all $probed files"
else fail TS-05 "a moved-out key is still written" "$(tr '\n' ' ' <<<"$present")"; fi

echo ""
echo "  Passed: $PASS   Failed: $FAIL   Skipped: $SKIP"
[ "$FAIL" -gt 0 ] && exit 1
exit 0
