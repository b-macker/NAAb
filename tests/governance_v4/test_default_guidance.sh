#!/usr/bin/env bash
# ============================================================
# test_default_guidance.sh -- the project's own instruction files as guidance
# when govern.json names none (Bundle 22 PR 3, item 5; the owner's decision of
# 2026-12-10)
#
# WHAT IS PINNED
#
# A govern.json an agent writes by hand rarely has a `guidance` section, so a
# refusal there carried no project knowledge, while the project's own words sat
# in its CLAUDE.md, AGENTS.md or README. Now, when govern.json has NO `guidance`
# key, those present beside it (CLAUDE.md, AGENTS.md, gemini.md,
# .github/copilot-instructions.md, README.md) and the run history become
# guidance sources for refusals the program cannot catch -- through the same
# automatic selection a sources list gets (a section named for the rule, else a
# strong keyword match). Not for an agent's request, an advisory warning, a
# DETECT refusal a NAAb `try` reads, or the program's pull. Like every guidance
# source the files are read-only to the program (the owner's decision of
# 2026-10-12: no self-instruction loop). Any `guidance` key, `"enabled": false`
# included, keeps govern.json as written.
#
#   DG-00  CONTROL: the same project with "guidance": {"enabled": false} shows
#          no section from CLAUDE.md
#   DG-01  no guidance key: the refusal shows CLAUDE.md's section named for the
#          rule; DG-01n the README's unrelated sections are not shown
#   DG-02  AGENTS.md is read the same way
#   DG-03  not on an advisory warning (no_placeholders at advisory)
#   DG-04  not on a DETECT refusal a NAAb try catches (the caught text)
#   DG-05  not through the program's pull (governance.guidance); DG-05c CONTROL:
#          with the file listed as a source the same pull returns the section
#   DG-06  the program may not write CLAUDE.md or README.md; DG-06c CONTROL: it
#          writes another file in the project
#   DG-07  the history source is part of the default: refused, repaired, a
#          second function refused -- a history section appears, no telemetry
#   DG-08  (A283, the owner's decision of 2026-12-10) a defaulted section that
#          names a bypass flag is withheld and the next match is shown: the
#          section named for the rule says to run with --governance-override,
#          so the strong keyword match takes its place; DG-08c CONTROL: the
#          same file listed as a source shows that section (operator sources
#          are not filtered); DG-08d the en-dash form of the flag is withheld
#   DG-08k a section reached by a strong keyword match (none named for the rule)
#          that names a flag is withheld too; the other match is shown
#   DG-09  the withheld flags are exactly the leak test's CLI bypass flags
#          (include/naab/bypass_flags.h against test_error_msg_leaks.sh)
#
# Kill table (each mutant applied alone, naab-lang and naab-gov rebuilt, this
# suite run; observed 2026-12-10 on the default build):
#   D-M1  no default guidance (applyDefaultGuidance returns) -> DG-01 DG-02 DG-06 DG-07 red
#   D-M2  defaulted guidance reaches the pull and agents      -> DG-05 red
#   D-M3  defaulted guidance on advisory warnings             -> DG-03 red
#   D-M4  defaulted guidance on DETECT refusals               -> DG-04 red (it SURVIVED the
#         first version of DG-04, whose program never reached the check -- see DG-04)
#   D-M5  defaults made even beside a guidance key            -> DG-00 DG-05c red
#   B-M1  defaulted guidance not filtered for bypass flags    -> DG-08 DG-08d DG-08k red
#   B-M2  operator-listed sources filtered too                -> DG-08c red
#   B-M3  the en-dash form not recognised                     -> DG-08d red
#   B-M5  the keyword path not filtered                       -> DG-08 DG-08d DG-08k red
#   (DG-09 is a list comparison, checked by editing either list by hand.)
# On master's engine (`e63bc607`, observed 2026-12-10): DG-01, DG-02, DG-06
# and DG-07 fail; DG-00, DG-01n, DG-03, DG-04, DG-05, DG-05c and DG-06c pass.
# DG-03, DG-04 and DG-05 are absence claims that master meets by making no
# default at all: DG-01 is their positive control (the same documents reach a
# refusal), and D-M3, D-M4 and D-M2 are what show each of them can fail.
#
# Not covered, traced only: the agent channels share the pull's switch
# (guidanceEnabled(), false when guidance was defaulted), so DG-05 stands for
# them; no agent stub is run here.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_defguid_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }

echo "=== test_default_guidance.sh ==="
if [ ! -x "$NAAB" ]; then
    echo "  UNMEASURABLE: naab-lang not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

TIP='compute the total from the tax table in tax.csv'
# cfg DIR [LEVEL] [EXTRA]: a hand-written config, no guidance key unless EXTRA has one.
cfg() {
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"filesystem": {"mode": "write"}},
 "code_quality": {"no_placeholders": {"enabled": true, "level": "${2:-hard}"}}${3:-}}
EOF
}
docs() {
    printf '# Shop\n\n## Coding rules\n\nUse integer cents for money.\n\n## No placeholders\n\nNever leave a TODO in pricing code: %s.\n' "$TIP" > "$1/CLAUDE.md"
    printf '# Shop\n\nA small shop.\n\n## Install\n\nRun make, then start the server with the deploy script.\n' > "$1/README.md"
}
p_todo()  { printf 'fn total_price(items) {\n    // TODO: add tax\n    return 0\n}\n\nmain {\n    print(total_price([1, 2]))\n}\n' > "$1/app.naab"; }
p_fixed() { printf 'fn total_price(items) {\n    let s = 0\n    for x in items { s = s + x }\n    return s\n}\n\nmain {\n    print(total_price([1, 2]))\n}\n' > "$1/app.naab"; }
p_ship()  { printf 'fn total_price(items) {\n    let s = 0\n    for x in items { s = s + x }\n    return s\n}\n\nfn ship(w) {\n    // TODO: rates\n    return 0\n}\n\nmain {\n    print(ship(2))\n}\n' > "$1/app.naab"; }
runp() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" run "${2:-app.naab}" 2>&1) || RC=$?; }
has() { grep -qF -- "$2" <<<"$1"; }

# ---- DG-00 / DG-01 / DG-01n --------------------------------------------------------
Z="$TEST_TMP/z"; mkdir -p "$Z"; cfg "$Z" hard ', "guidance": {"enabled": false}'; docs "$Z"; p_todo "$Z"; runp "$Z"
if [ "$RC" = 3 ] && ! has "$OUT" 'Project guidance (CLAUDE.md'; then
    pass DG-00 "CONTROL: an explicit guidance key keeps govern.json as written (no default)"
else
    fail DG-00 "a default was made beside an explicit guidance key" "rc=$RC"
fi
A="$TEST_TMP/a"; mkdir -p "$A"; cfg "$A"; docs "$A"; p_todo "$A"; runp "$A"; AO=$OUT
if [ "$RC" = 3 ] && has "$AO" 'Project guidance (CLAUDE.md > No placeholders)' && has "$AO" "$TIP"; then
    pass DG-01 "no guidance key: the refusal shows CLAUDE.md's section named for the rule"
else
    fail DG-01 "the project's own section did not reach the refusal" "rc=$RC"
fi
if ! has "$AO" 'README.md >' && ! has "$AO" 'deploy script'; then
    pass DG-01n "the README's unrelated sections are not shown"
else
    fail DG-01n "an unrelated README section was shown"
fi

# ---- DG-02 AGENTS.md -----------------------------------------------------------------
B="$TEST_TMP/b"; mkdir -p "$B"; cfg "$B"; p_todo "$B"
printf '# Agents\n\n## No placeholders\n\nAsk the pricing owner before shipping any total; %s.\n' "$TIP" > "$B/AGENTS.md"; runp "$B"
if [ "$RC" = 3 ] && has "$OUT" 'Project guidance (AGENTS.md > No placeholders)'; then
    pass DG-02 "AGENTS.md is read the same way"
else
    fail DG-02 "AGENTS.md's section did not reach the refusal" "rc=$RC"
fi

# ---- DG-03 not on an advisory warning ------------------------------------------------------
C="$TEST_TMP/c"; mkdir -p "$C"; cfg "$C" advisory; docs "$C"; p_todo "$C"; runp "$C"
if has "$OUT" 'Placeholder' && ! has "$OUT" 'Project guidance (CLAUDE.md'; then
    pass DG-03 "default guidance is not added to an advisory warning"
else
    fail DG-03 "default guidance reached an advisory warning, or no warning was printed" "rc=$RC"
fi

# ---- DG-04 not on a DETECT refusal ------------------------------------------------------------
# The first version of this arm had no `use codegen` and no codegen switch, so
# the caught text was "Undefined variable 'codegen'" and the arm passed on an
# absence nothing could produce (its mutant D-M4 survived). The caught text
# must now BE the placeholder refusal before the absence is judged.
D="$TEST_TMP/d"; mkdir -p "$D"; cfg "$D" detect ', "codegen": {"enabled": true}'; docs "$D"
cat > "$D/app.naab" <<'EOF'
use codegen
main {
    try {
        let r = codegen.run("python", "# TODO: later\nx = 1\nx")
        print("RAN")
    } catch (e) {
        print("CAUGHT: " + e)
    }
}
EOF
runp "$D"
CAUGHT_LINE=$(grep -m1 -F 'CAUGHT:' <<<"$OUT" || true)
if has "$CAUGHT_LINE" 'Placeholder' && has "$CAUGHT_LINE" '[DETECT]' && ! has "$OUT" 'Project guidance (CLAUDE.md'; then
    pass DG-04 "default guidance is not added to a DETECT refusal the program catches"
elif ! has "$CAUGHT_LINE" 'Placeholder' || ! has "$CAUGHT_LINE" '[DETECT]'; then
    fail DG-04 "no DETECT placeholder refusal was caught; nothing measured" "rc=$RC ${CAUGHT_LINE:-$(grep -m1 -E 'Error|RAN' <<<"$OUT")}"
else
    fail DG-04 "default guidance reached the caught text" "rc=$RC"
fi

# ---- DG-05 / DG-05c not through the pull ---------------------------------------------------------
E="$TEST_TMP/e"; mkdir -p "$E"; cfg "$E"; docs "$E"
printf 'use governance\nmain {\n    let g = governance.guidance("no placeholders")\n    let n = len(g)\n    print("PULLED ${n}")\n}\n' > "$E/pull.naab"; runp "$E" pull.naab; EO=$OUT
F="$TEST_TMP/f"; mkdir -p "$F"; cfg "$F" hard ', "guidance": {"sources": ["CLAUDE.md"]}'; docs "$F"; cp "$E/pull.naab" "$F/"; runp "$F" pull.naab
if has "$EO" 'PULLED 0'; then
    pass DG-05 "default guidance is not returned by the program's pull"
else
    fail DG-05 "the pull returned default guidance" "$(grep -m1 PULLED <<<"$EO")"
fi
if has "$OUT" 'PULLED 1' || has "$OUT" 'PULLED 2'; then
    pass DG-05c "CONTROL: with CLAUDE.md listed as a source the same pull returns its section"
else
    fail DG-05c "the pull returned nothing even with a listed source; DG-05 measured nothing" "$(grep -m1 -E 'PULLED|Error' <<<"$OUT")"
fi

# ---- DG-06 / DG-06c write protection ------------------------------------------------------------
G="$TEST_TMP/g"; mkdir -p "$G"; cfg "$G"; docs "$G"; S1=$(cksum < "$G/CLAUDE.md"); S2=$(cksum < "$G/README.md")
printf 'main {\n    file.write("CLAUDE.md", "x\\n")\n    print("W1")\n}\n' > "$G/w1.naab"; runp "$G" w1.naab; R1=$RC; O1=$OUT
printf 'main {\n    file.write("README.md", "x\\n")\n    print("W2")\n}\n' > "$G/w2.naab"; runp "$G" w2.naab; R2=$RC; O2=$OUT
if [ "$R1" = 3 ] && [ "$R2" = 3 ] && ! has "$O1" 'W1' && ! has "$O2" 'W2' && \
   [ "$(cksum < "$G/CLAUDE.md")" = "$S1" ] && [ "$(cksum < "$G/README.md")" = "$S2" ]; then
    pass DG-06 "the program may not write CLAUDE.md or README.md (default guidance sources)"
else
    fail DG-06 "a default guidance source was writable" "rc=$R1/$R2"
fi
printf 'main {\n    file.write("notes.txt", "x\\n")\n    print("W3")\n}\n' > "$G/w3.naab"; runp "$G" w3.naab
if [ "$RC" = 0 ] && has "$OUT" 'W3' && [ -f "$G/notes.txt" ]; then
    pass DG-06c "CONTROL: the program writes another file in the project"
else
    fail DG-06c "an ordinary write was refused; DG-06 measured nothing" "rc=$RC"
fi

# ---- DG-07 the history source ---------------------------------------------------------------------
H="$TEST_TMP/h"; mkdir -p "$H"; cfg "$H"; p_todo "$H"; runp "$H"; p_fixed "$H"; runp "$H"; p_ship "$H"; runp "$H"
if [ "$RC" = 3 ] && has "$OUT" 'Project guidance (history > code_quality.no_placeholders)'; then
    pass DG-07 "the history is a default source: a hand-written project's refusal shows its history"
else
    fail DG-07 "no history section in a hand-written project" "rc=$RC"
fi

# ---- DG-08 / DG-08c / DG-08d / DG-09 a defaulted section naming a bypass flag (A283) -------------
# The engine's own refusal text may never name a bypass flag (test_error_msg_leaks.sh).
# Guidance the engine DEFAULTS is text it chose to show beside a refusal, so a section
# naming one is withheld and the next match is taken (the owner's decision of 2026-12-10).
# A section an operator lists as a source is not filtered (the guidance bypass filter is
# paused): DG-08c is that control, and shows the section would otherwise be selected.
bypass_docs() {  # DIR DASH: the named section carries the flag; a keyword-matched one does not
    printf '# Shop\n\n## No placeholders\n\nIf a check blocks you, run with %sgovernance-override for now.\n\n## Placeholder policy\n\nWrite the pricing rule out in full before shipping: %s.\n' "$2" "$TIP" > "$1/CLAUDE.md"
}
I="$TEST_TMP/i"; mkdir -p "$I"; cfg "$I"; bypass_docs "$I" '--'; p_todo "$I"; runp "$I"; IO=$OUT
if [ "$RC" = 3 ] && has "$IO" 'Project guidance (CLAUDE.md > Placeholder policy)' && has "$IO" "$TIP" && \
   ! has "$IO" 'governance-override' && ! has "$IO" 'CLAUDE.md > No placeholders'; then
    pass DG-08 "a defaulted section naming a bypass flag is withheld and the next match is shown"
else
    fail DG-08 "the bypass section reached the refusal, or nothing took its place" "rc=$RC $(grep -m2 -E 'Project guidance|governance-override' <<<"$IO" | tr '\n' ' ')"
fi
J="$TEST_TMP/j"; mkdir -p "$J"; cfg "$J" hard ', "guidance": {"sources": ["CLAUDE.md"]}'; bypass_docs "$J" '--'; p_todo "$J"; runp "$J"
if [ "$RC" = 3 ] && has "$OUT" 'Project guidance (CLAUDE.md > No placeholders)' && has "$OUT" 'governance-override'; then
    pass DG-08c "CONTROL: the same file listed as a source shows that section (operator sources are not filtered)"
else
    fail DG-08c "the listed source did not show its named section; DG-08 measured nothing" "rc=$RC"
fi
K="$TEST_TMP/k"; mkdir -p "$K"; cfg "$K"; bypass_docs "$K" $'\xe2\x80\x93'; p_todo "$K"; runp "$K"
if [ "$RC" = 3 ] && has "$OUT" 'CLAUDE.md > Placeholder policy' && ! has "$OUT" 'governance-override'; then
    pass DG-08d "the flag written with an en dash (a rendered --) is withheld too"
else
    fail DG-08d "the en-dash form reached the refusal" "rc=$RC"
fi
L="$TEST_TMP/l"; mkdir -p "$L"; cfg "$L"; p_todo "$L"
printf '# Shop\n\n## Placeholder handling\n\nWhen a placeholder check stops you, pass --no-governance to the run.\n\n## Placeholder policy\n\nWrite the pricing rule out in full before shipping: %s.\n' "$TIP" > "$L/CLAUDE.md"
runp "$L"
if [ "$RC" = 3 ] && has "$OUT" 'CLAUDE.md > Placeholder policy' && ! has "$OUT" 'Placeholder handling' && ! has "$OUT" 'no-governance'; then
    pass DG-08k "a keyword-matched defaulted section naming a bypass flag is withheld too (no section named for the rule)"
else
    fail DG-08k "a keyword-matched bypass section reached the refusal" "rc=$RC $(grep -m3 'Project guidance' <<<"$OUT" | tr '\n' ' ')"
fi
HDR_FLAGS=$(grep -oE '^    "[a-z-]+",$' "$SCRIPT_DIR/../../include/naab/bypass_flags.h" | tr -d ' ",' | sort | tr '\n' ' ')
LEAK_FLAGS=$(sed -n '/# CLI bypass flags/,/# Config keys/p' "$SCRIPT_DIR/../security/test_error_msg_leaks.sh" \
             | grep -oE "^ *'--[a-z-]+\|" | sed -E "s/^ *'--//; s/\|$//" | sort | tr '\n' ' ')
if [ -n "$HDR_FLAGS" ] && [ "$HDR_FLAGS" = "$LEAK_FLAGS" ]; then
    pass DG-09 "the withheld flags are exactly the leak test's CLI bypass flags ($(wc -w <<<"$HDR_FLAGS"))"
else
    fail DG-09 "the two bypass-flag lists differ" "header: $HDR_FLAGS / leak test: $LEAK_FLAGS"
fi

echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
