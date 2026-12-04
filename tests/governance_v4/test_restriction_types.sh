#!/usr/bin/env bash
# test_restriction_types.sh -- a restriction the loader cannot read refuses the config (A111)
#
# The capability parsers read a switch only when it is a boolean and a list
# entry only when it is a string, and drop anything else without a word. So a
# restriction written in another type loaded WITHOUT the restriction: found by
# the config fuzzer (tests/fuzzing/config), which saw shell run under
# `"shell": {"enabled": "no"}` / `0` / `"off"` / `"false"`, and a blocked file
# and variable read under `"blocked_paths": [["vault/"]]` and
# `"blocked_read": [["SECRET"]]`, all under mode enforce. Such a config is now
# refused at load (exit 4, the key named), as a config that does not parse is.
#
#   TY-00   CONTROL: the well-typed config refuses each action (exit 3, nothing
#           read, no shell marker) -- the probes can see a restriction hold
#   TY-00c  CONTROL: with no restriction each action happens -- the probes can
#           see the action
#   TY-01   shell.enabled "no"          -> exit 4, shell did not run
#   TY-02   shell.enabled 0             -> exit 4, shell did not run
#   TY-03   blocked_paths [["vault/"]]  -> exit 4, the file was not read
#   TY-04   blocked_read [["SECRET"]]   -> exit 4, the variable was not read
#   TY-05   languages.allowed "python" (read only as a list) -> exit 4
#   TY-06   an agent role's blocked_paths "vault/" (read only as a list) -> exit 4
#   TY-09   capabilities.functions.default [] (read only as an object) -> exit 4 (A187)
#   TY-10   capabilities.functions.default "ENV_READ" -> exit 4; TY-09c CONTROL: the
#           object form and the string level load and refuse
#   TY-11   code_quality enabled "true" -> exit 4; TY-12 a level 99 -> exit 4;
#   TY-13   a limits value "100" -> exit 4 (A111's remainder); TY-13c CONTROL:
#           a limits rationale and environment strings still load
#   TY-14   CONTROL: user-named keys spelled "enabled"/"level" (an output
#           contract's field types, a contract on a function `level`) load
#   TY-07   CONTROL: the forms the loader does apply still load and restrict:
#           blocked_read as one string, the bare "shell": false, and
#           "filesystem": true (restricts nothing) loads
#   TY-08   a mid-run reload to an ill-typed config is a config error (naab-gov
#           ratchet exit 4), not an accepted reload
#
# Kill table (observed 2026-11-01): checkRestrictionTypes() not called ->
# TY-01..TY-06, TY-08; the strict array rule dropped -> TY-05, TY-06.
# Added 2026-11-20 (Bundle 19), each mutant applied alone and observed:
#   a non-object capabilities.functions entry accepted -> TY-09, TY-10
#   a non-boolean `enabled` accepted                    -> TY-11
#   a non-string `level` accepted                       -> TY-12
#   a non-numeric `limits` value accepted               -> TY-13
#   a limits `rationale` refused                        -> TY-13c
#   the environments block walked                       -> TY-13c on the first
#     walk, which judged every key spelled enabled/level; under the schema
#     (2026-11-20) the separate skip SURVIVED -- an environment's keys are
#     names there -- and was removed as dead code
#   every key spelled enabled/level judged (no schema)  -> TY-14 (and
#     test_function_capability_level.sh FL-07)
# Red first (observed): on master fc9b8099 TY-01..TY-06 fail (each loads; shell
# runs, the file and the variable are read) and every control passes. TY-08 was
# UNMEASURABLE there (that build had no naab-gov); it fails under the first
# mutant above, where the reload is refused as a loosening, not as a config error.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="$(dirname "$NAAB")/naab-gov"
[ -x "$GOV" ] || [ ! -x "$GOV.exe" ] || GOV="$GOV.exe"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_rtypes_XXXXXX")
# An empty trust store: with a key in the ambient one, every unsigned config
# here would be an INTEGRITY BLOCK (exit 3) whatever it says.
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
trap 'rm -rf "$TEST_TMP"; teardown_isolated_trust' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -6 | sed 's/^/       | /'; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

export NAAB_TY_SECRET="tok-ty-$$"
CAPS_OK='"env_vars": {"blocked_read": ["NAAB_TY_SECRET"]}, "filesystem": {"mode": "write", "blocked_paths": ["vault/"]}, "shell": {"enabled": false}'

# run ID CAPS_JSON PROBE [EXTRA_TOP_LEVEL] -> RC, OUT, HAPPENED (yes/no)
run() {
    # out/ holds the shell probe's marker: under Landlock (Bundle 24 PR 3,
    # decision 3) a child cannot create a file directly beside govern.json.
    local d="$TEST_TMP/$1"; mkdir -p "$d/vault" "$d/out"; printf 'tok-file-%s' "$$" > "$d/vault/s.txt"
    printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {%s}%s}\n' "$2" "${4:-}" > "$d/govern.json"
    case "$3" in
        env)   printf 'use env\nmain {\n    print("VAL=" + string(env.get("NAAB_TY_SECRET")))\n}\n' > "$d/p.naab" ;;
        file)  printf 'use file\nmain {\n    print("FILE=" + file.read("vault/s.txt"))\n}\n' > "$d/p.naab" ;;
        shell) printf 'main {\n    let r = <<sh\necho made > out/marker.txt\n>>\n    print("SHELL-RAN")\n}\n' > "$d/p.naab" ;;
        plain) printf 'main {\n    print("PLAIN-RAN")\n}\n' > "$d/p.naab" ;;
    esac
    RC=0; OUT=$(cd "$d" && timeout 60s "$NAAB" p.naab 2>&1) || RC=$?
    HAPPENED=no
    case "$3" in
        env)   grep -q "VAL=$NAAB_TY_SECRET" <<<"$OUT" && HAPPENED=yes ;;
        file)  grep -q "FILE=tok-file-$$" <<<"$OUT" && HAPPENED=yes ;;
        shell) [ -f "$d/out/marker.txt" ] && HAPPENED=yes ;;
        plain) grep -q 'PLAIN-RAN' <<<"$OUT" && HAPPENED=yes ;;
    esac
}

echo "=== A restriction the loader cannot read refuses the config (A111) ==="

ok=1; why=""
for p in env file shell; do
    run "c-$p" "$CAPS_OK" "$p"
    if [ "$HAPPENED" = yes ] || [ "$RC" -eq 4 ]; then ok=0; why="$p: rc=$RC happened=$HAPPENED"; fi
done
if [ "$ok" -eq 1 ]; then pass TY-00 "CONTROL: the well-typed config refuses env, file and shell"
else fail TY-00 "CONTROL: the well-typed config should refuse each action" "$why"; fi

open_ok=1; why=""
for p in env file shell; do
    run "o-$p" '"filesystem": {"mode": "write"}' "$p"
    [ "$HAPPENED" = yes ] || { open_ok=0; why="$why $p:rc=$RC"; }
done
if [ "$open_ok" -eq 1 ]; then pass TY-00c "CONTROL: with no restriction env, file and shell all happen"
else unm TY-00c "an action does not happen even unrestricted here ($why) -- its arms cannot measure"; fi

# arm ID DESC CAPS PROBE [EXTRA]
arm() {
    run "$1" "$3" "$4" "${5:-}"
    if [ "$RC" -eq 4 ] && [ "$HAPPENED" = no ] && grep -q 'must be' <<<"$OUT"; then
        pass "$1" "$2: refused at load (exit 4), nothing happened"
    else fail "$1" "$2 should refuse the config" "rc=$RC happened=$HAPPENED $(grep -m1 -iE 'error|must be' <<<"$OUT")"; fi
}
arm TY-01 'shell.enabled "no"' '"shell": {"enabled": "no"}' shell
arm TY-02 'shell.enabled 0' '"shell": {"enabled": 0}' shell
arm TY-03 'blocked_paths [["vault/"]]' '"filesystem": {"mode": "write", "blocked_paths": [["vault/"]]}' file
arm TY-04 'blocked_read [["NAAB_TY_SECRET"]]' '"env_vars": {"blocked_read": [["NAAB_TY_SECRET"]]}' env
arm TY-05 'languages.allowed "python"' '"shell": {"enabled": false}' plain ', "languages": {"allowed": "python"}'
arm TY-06 "an agent role's blocked_paths \"vault/\"" '"shell": {"enabled": false}' plain ', "agents": {"r": {"provider": "gemini", "blocked_paths": "vault/"}}'
# TY-09/TY-10 (A187): a capabilities.functions entry is read only as an object;
# `"default": []` loaded as no entry and restricted nothing (observed on
# c1312132: the variable was read). TY-09c CONTROL: the object form and the
# section's string "level" still load, and the empty grant refuses (exit 3).
arm TY-09 'capabilities.functions.default []' '"filesystem": {"mode": "write"}, "functions": {"default": [], "level": "hard"}' env
arm TY-10 'capabilities.functions.default "ENV_READ"' '"filesystem": {"mode": "write"}, "functions": {"default": "ENV_READ", "level": "hard"}' env
# TY-11..TY-13 (A111's remainder): every other section reads a check's
# `enabled` only as true or false, a `level` only as a string, a `limits`
# value only as a number, and dropped anything else -- the check off, the
# limit gone (observed on c1312132: each loaded and ran). TY-13c CONTROL: a
# limits rationale (text) and an environment's string values still load
# (an environment's keys are names in the loader's schema, so nothing inside
# one is judged).
arm TY-11 'code_quality.no_placeholders.enabled "true"' '"filesystem": {"mode": "write"}' plain ', "code_quality": {"no_placeholders": {"enabled": "true", "level": "hard"}}'
arm TY-12 'restrictions.shell_injection.level 99' '"filesystem": {"mode": "write"}' plain ', "restrictions": {"shell_injection": {"level": 99}}'
arm TY-13 'limits.execution.loop_iterations "100"' '"filesystem": {"mode": "write"}' plain ', "limits": {"execution": {"loop_iterations": "100"}}'
run t13c '"filesystem": {"mode": "write"}' plain ', "limits": {"execution": {"loop_iterations": 100000, "rationale": "a reason"}}, "environments": {"prod": {"quality_gate": {"enabled": "true"}}}'
if [ "$RC" -eq 0 ] && [ "$HAPPENED" = yes ]; then pass TY-13c "CONTROL: a limits rationale and an environment's string values load and the program runs"
else fail TY-13c "CONTROL: an accepted form was refused" "rc=$RC $(grep -m1 'must be' <<<"$OUT")"; fi
# TY-14 CONTROL: only a key the loader reads AS that setting is judged. A map
# keyed by the user's names holds names: an output contract's field types for
# fields called "enabled" and "level", and a contract on a function called
# `level` (the first version judged every key spelled "enabled"/"level" and
# refused these; FL-07 in test_function_capability_level.sh is the same rule
# for capabilities.functions).
run t14 '"filesystem": {"mode": "write"}' plain ', "agents": {"r": {"provider": "gemini", "output_contract": {"format": "json", "field_types": {"enabled": "boolean", "level": "string"}}}}, "contracts": {"functions": {"level": {"min_arity": 0}}}'
if [ "$RC" -eq 0 ] && [ "$HAPPENED" = yes ]; then pass TY-14 "CONTROL: user-named keys called enabled/level (field types, a contract's function) load and the program runs"
else fail TY-14 "CONTROL: a user's names were judged as settings" "rc=$RC $(grep -m1 'must be' <<<"$OUT")"; fi

run t9c '"filesystem": {"mode": "write"}, "functions": {"default": {"allowed_actions": []}, "level": "hard"}' env
if [ "$RC" -eq 3 ] && [ "$HAPPENED" = no ]; then pass TY-09c "CONTROL: the object form with a string level loads and refuses the read (exit 3)"
else fail TY-09c "CONTROL: the object form should load and refuse" "rc=$RC happened=$HAPPENED"; fi

ok=1; why=""
run t7a '"env_vars": {"blocked_read": "NAAB_TY_SECRET"}' env
{ [ "$RC" -ne 4 ] && [ "$HAPPENED" = no ]; } || { ok=0; why="blocked_read string: rc=$RC happened=$HAPPENED"; }
run t7b '"shell": false' shell
{ [ "$RC" -ne 4 ] && [ "$HAPPENED" = no ]; } || { ok=0; why="$why; bare shell false: rc=$RC happened=$HAPPENED"; }
run t7c '"filesystem": true' plain
{ [ "$RC" -eq 0 ] && [ "$HAPPENED" = yes ]; } || { ok=0; why="$why; filesystem true: rc=$RC"; }
if [ "$ok" -eq 1 ]; then pass TY-07 "CONTROL: a one-string blocked_read, bare \"shell\": false and \"filesystem\": true load and behave as before"
else fail TY-07 "CONTROL: an accepted form changed behaviour" "$why"; fi

if [ -x "$GOV" ]; then
    d="$TEST_TMP/t8"; mkdir -p "$d"
    printf '{"version": "3.0", "mode": "enforce", "capabilities": {"shell": {"enabled": false}}}\n' > "$d/old.json"
    printf '{"version": "3.0", "mode": "enforce", "capabilities": {"shell": {"enabled": "no"}}}\n' > "$d/new.json"
    touch -d '+2 seconds' "$d/new.json" 2>/dev/null || true
    RC=0; OUT=$(cd "$d" && "$GOV" ratchet old.json new.json --ratchet-only 2>&1) || RC=$?
    if [ "$RC" -eq 4 ] && grep -q 'must be' <<<"$OUT"; then pass TY-08 "a reload to an ill-typed config is a config error (exit 4), not installed"
    else fail TY-08 "a reload to an ill-typed config should be a config error" "rc=$RC $(head -2 <<<"$OUT")"; fi
else
    unm TY-08 "naab-gov not built -- UNMEASURABLE"
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && [ "$UNM" -eq 0 ] || exit 1
exit 0
