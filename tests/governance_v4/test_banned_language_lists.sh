#!/usr/bin/env bash
# ============================================================
# test_banned_language_lists.sh -- banned_keywords, banned_globals and
# banned_namespaces refuse a block that names a listed name (X14 / A325, A326)
#
# languages.per_language.<lang>.banned_keywords / banned_globals /
# banned_namespaces were parsed (since bcf647a0), unioned under extends
# (314bccfd), ratcheted as `order superset` (184bc37e), counted by
# `naab-gov context` (4cdfa5ee) and written by the template (python, ruby,
# csharp) and by `naab-lang init` (csharp banned_namespaces) -- and read by no
# check. Observed 2026-12-19 on 5b3fc793: python banned_keywords ["lambda"] ran
# a lambda, exit 0, no warning, where banned_functions in the same block
# refuses (exit 3). ratchet_classification.txt said of all three "traced: the
# check refuses each listed name", quoting banned_functions' code. Classified:
# never built.
#
# Decided 2026-12-19 (the owner's rule of 2026-11-16: a setting whose meaning is
# clear is wired; this suite's first version accepted either remedy): WIRED.
# checkBannedFunctions() refuses each listed name at HARD, naming the key,
# through literalNameMatches() -- the banned_functions matcher bounded at both
# ends of a name -- and the NAAb-text gate before it asks every list
# (LanguageConfig::hasBanList()), not banned_functions alone. So a load warning
# no longer passes an arm: a change back to silence or to "warn only" fails.
#
#   per case C (KW python banned_keywords, GL python banned_globals, NS python
#   banned_namespaces, RG ruby banned_globals, CS csharp banned_namespaces):
#   C      a block using the listed name: refused (exit 3) naming the key
#   C-ok   CONTROL the same key set, a block NOT using the name runs (exit 0)
#   LANG-ctl CONTROL per language: banned_functions in the same block refuses
#          (exit 3) -- the per-language pipeline is live for that executor;
#          without it C is UNMEASURABLE
#   BND    "os" listed: a block naming `osmosis` runs -- the name ends where a
#          name ends (literalNameMatches' end bound)
#   NK     NAAb's own code: naab.banned_keywords ["while"] refuses a program
#          using `while`, with no naab banned_functions set (the gate)
#   NK-ok  CONTROL the same config, a program without `while` runs
#   SH     CONTROL the shared matcher is unchanged: banned_functions "x14ev"
#          (no parenthesis) still refuses `x14evaluate` -- the end bound is not
#          added to banned_functions, which would loosen it
#   SEP    banned_commands "echo x14_cmd" refuses `echo x14_cmd; echo next`:
#          an entry with a space ends at a shell delimiter, not only at
#          whitespace (3dad4a40's "word boundary"; `rm -rf /;` went past
#          init's own `rm -rf /`)
#   SEPQ   ... and `sh -c "echo x14_cmd"`: banned_commands reads the block with
#          its strings kept too, and a quote ends the entry
#   SEP-ok CONTROL `echo x14_cmdline` still runs: the entry still ends at a word
#   H-00   CONTROL a plain program runs (a dead binary stops the suite as FAIL)
#   H-01   neither python nor ruby live: FAIL, since nothing could be observed
#   CS has no working csharp compiler on most runners: UNMEASURABLE, never PASS.
#
# Kill table (each mutant applied alone to the fix, rebuilt, this suite run;
# observed 2026-12-19, build/ at the fix):
#   K1 the three lists not checked                    KW GL NS RG NK
#   K2 names matched without the end bound            BND
#   K3 the end bound added to banned_functions too    SH
#   K4 the NAAb gate back to banned_functions alone   NK
#   K5 any listed name refuses every block            KW-ok GL-ok NS-ok RG-ok BND NK-ok
#   K6 a spaced entry ends at whitespace only (master) SEP SEPQ
#   K7 a spaced entry ends anywhere (no end bound)     SEP-ok
#   K8 banned_commands reads the stripped text only    SEPQ
# Red first (observed 2026-12-19 on 5b3fc793): KW GL NS RG NK SEP SEPQ fail;
# BND, SH, SEP-ok and every control pass.
#
# Usage: test_banned_language_lists.sh [path/to/naab-lang]
# Exit 1 on any FAIL (a control that did not hold is a FAIL); 0 otherwise, with
# UNMEASURABLE arms printed for skip_tally.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-${NAAB:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_bll_XXXXXX")
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | tail -6 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }
V=$("$NAAB" --version 2>&1 || true); grep -q "^naab-lang " <<<"$V" || { echo "UNMEASURABLE: $NAAB is not naab-lang"; exit 1; }

# go ID LANG LISTKEY LISTJSON CODE -> RC, OUT. CODE "" writes a program with no
# polyglot block (the load-time warning is still observable).
go() {
    local d="$W/$1"; mkdir -p "$d"
    printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"languages":{"per_language":{"%s":{"%s":%s}}}}\n' \
        "$2" "$3" "$4" > "$d/govern.json"
    if [ -n "$5" ]; then printf 'main {\n    let r = <<%s\n%s\n>>\n    print("R=" + r)\n    print("DONE")\n}\n' "$2" "$5" > "$d/p.naab"
    else printf 'main {\n    print("DONE")\n}\n' > "$d/p.naab"; fi
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
}
ran() { [ "$RC" -eq 0 ] && grep -q "^DONE" <<<"$OUT"; }
refused_naming() { [ "$RC" -eq 3 ] && ! grep -q "^DONE" <<<"$OUT" && grep -qF "languages.per_language.$1.$2" <<<"$OUT"; }

declare -A LIVE
langctl() {  # langctl LANG BANNED_FN CODE_USING_IT CODE_PLAIN
    go "ctl_$1" "$1" banned_functions "[\"$2\"]" "$3"
    if [ "$RC" -eq 3 ] && grep -qF "banned_functions" <<<"$OUT"; then
        go "ctl_ok_$1" "$1" banned_functions "[\"$2\"]" "$4"
        if ran; then pass "$1-ctl" "CONTROL: $1 banned_functions refuses, and a plain block runs"; LIVE[$1]=1; return; fi
    fi
    unm "$1-ctl" "the $1 executor / per-language pipeline is not live here (rc=$RC)"; LIVE[$1]=0
}

case_() {  # case_ ID LANG KEY LISTJSON CODE_USING CODE_PLAIN
    local id="$1" lang="$2" key="$3" list="$4" use="$5" plain="$6"
    if [ "${LIVE[$lang]:-0}" -ne 1 ]; then
        unm "$id" "no live $lang executor: the refusal cannot be observed"
        unm "$id-ok" "no live $lang executor"
        return
    fi
    go "$id" "$lang" "$key" "$list" "$use"
    if refused_naming "$lang" "$key"; then pass "$id" "a block using a listed name is refused naming $lang.$key"
    else fail "$id" "$lang.$key $list: a block using it was not refused naming the key (rc=$RC)" "$OUT"; fi
    go "$id-ok" "$lang" "$key" "$list" "$plain"
    if ran; then pass "$id-ok" "CONTROL: with $key set, a block not using the name runs"
    else fail "$id-ok" "with $key set, a block NOT using the name was refused (over-refusal) (rc=$RC)" "$OUT"; fi
}

echo "== harness"
# H-00: a program with no polyglot block runs under the same config shape. A dead
# or wrong binary fails here, rather than turning every arm into UNMEASURABLE
# and the suite green -- in a regression test a probe that never ran reads as
# the bug FIXED.
go H00 python banned_functions '["eval("]' ""
if ran; then pass H-00 "CONTROL: naab-lang runs a plain program under this config"
else fail H-00 "naab-lang did not run a plain program (rc=$RC) -- nothing below can be measured" "$OUT"
     echo ""; echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"; exit 1; fi

echo "== controls: the per-language pipeline, per executor"
langctl python 'eval(' 'str(eval("1"))' '"1"'
langctl ruby 'eval(' 'eval("1").to_s' '"1"'
if command -v mcs >/dev/null 2>&1 || command -v dotnet >/dev/null 2>&1 || command -v csc >/dev/null 2>&1; then
    langctl csharp 'Process.Start(' 'System.Diagnostics.Process.Start("true"); return "1";' 'return "1";'
else unm csharp-ctl "no csharp compiler on PATH"; LIVE[csharp]=0; fi

if [ "${LIVE[python]:-0}" -ne 1 ] && [ "${LIVE[ruby]:-0}" -ne 1 ]; then
    fail H-01 "UNMEASURABLE: neither the python nor the ruby pipeline is live here -- remedy (a) cannot be observed for any case"
fi

echo "== X14: a block using a listed name"
case_ KW python banned_keywords '["lambda"]' 'f = lambda: "1"
f()' '"1"'
case_ GL python banned_globals '["x14_global"]' 'x14_global = "1"
x14_global' '"1"'
case_ NS python banned_namespaces '["os"]' 'import os
os.sep' '"1"'
case_ RG ruby banned_globals '["$x14_global"]' '$x14_global = "1"
$x14_global' '"1"'
case_ CS csharp banned_namespaces '["System.Diagnostics.Process"]' \
    'return System.Diagnostics.Process.GetCurrentProcess().Id.ToString();' 'return "1";'

echo "== the name's end, NAAb's own code, the shared matcher"
if [ "${LIVE[python]:-0}" -eq 1 ]; then
    go BND python banned_namespaces '["os"]' 'osmosis = "1"
osmosis'
    if ran; then pass BND "\"os\" listed: a block naming osmosis runs (the name ends where a name ends)"
    else fail BND "\"os\" listed: a block naming osmosis was refused (rc=$RC)" "$OUT"; fi
    go SH python banned_functions '["x14ev"]' 'x14evaluate = "1"
x14evaluate'
    if [ "$RC" -eq 3 ] && grep -qF "languages.per_language.python.banned_functions" <<<"$OUT"; then
        pass SH "CONTROL: banned_functions \"x14ev\" still refuses x14evaluate (its matcher is unchanged)"
    else fail SH "banned_functions \"x14ev\" no longer refuses x14evaluate: the shared matcher was narrowed (rc=$RC)" "$OUT"; fi
else
    unm BND "no live python executor"; unm SH "no live python executor"
fi
go SHC shell banned_commands '["echo x14_cmd"]' 'echo SHELL_LIVE'
if ran && grep -q "R=SHELL_LIVE" <<<"$OUT"; then
    go SEP shell banned_commands '["echo x14_cmd"]' 'echo x14_cmd; echo next'
    if refused_naming shell banned_commands; then pass SEP "banned_commands \"echo x14_cmd\" refuses \"echo x14_cmd; echo next\""
    else fail SEP "\"echo x14_cmd; echo next\" was not refused (rc=$RC)" "$OUT"; fi
    go SEPQ shell banned_commands '["echo x14_cmd"]' 'sh -c "echo x14_cmd"'
    if refused_naming shell banned_commands; then pass SEPQ "... and sh -c \"echo x14_cmd\" (a quote ends the entry)"
    else fail SEPQ "sh -c \"echo x14_cmd\" was not refused (rc=$RC)" "$OUT"; fi
    go SEP-ok shell banned_commands '["echo x14_cmd"]' 'echo x14_cmdline'
    if ran; then pass SEP-ok "CONTROL: echo x14_cmdline runs (the entry still ends at a word)"
    else fail SEP-ok "echo x14_cmdline was refused (rc=$RC)" "$OUT"; fi
else unm SEP "no live shell executor"; unm SEPQ "no live shell executor"; unm SEP-ok "no live shell executor"; fi
naabprog() {  # naabprog ID LISTJSON PROGRAM
    local d="$W/$1"; mkdir -p "$d"
    printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"languages":{"per_language":{"naab":{"banned_keywords":%s}}}}\n' "$2" > "$d/govern.json"
    printf '%s\n' "$3" > "$d/p.naab"
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
}
naabprog NK '["while"]' 'main {
    let i = 0
    while i < 2 { i = i + 1 }
    print("DONE")
}'
if refused_naming naab banned_keywords; then pass NK "naab.banned_keywords [\"while\"] refuses a program using while (no naab banned_functions set)"
else fail NK "naab.banned_keywords [\"while\"]: a program using while was not refused naming the key (rc=$RC)" "$OUT"; fi
naabprog NK-ok '["while"]' 'main {
    let i = 1
    print("DONE")
}'
if ran; then pass NK-ok "CONTROL: the same config, a program without while runs"
else fail NK-ok "a program without while was refused (rc=$RC)" "$OUT"; fi

echo ""
echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"
# An arm that could not be measured on this runner (no executor) prints
# UNMEASURABLE for tests/helpers/skip_tally.sh and does not fail the suite; a
# control that did not hold is a FAIL, never an UNMEASURABLE exit 0.
[ "$FAIL" -eq 0 ]
