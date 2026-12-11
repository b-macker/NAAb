#!/usr/bin/env bash
# ============================================================
# test_refusal_help.sh -- the help a refusal shows: the project first, nothing
# shown twice, help that grows with need (Bundle 22 PR 3, items 1 and 2)
#
# WHAT IS PINNED
#
# Observed 2026-12-10 on master `48121ea3`, a fresh `init` project: a first
# refusal printed 14 lines of the engine's generic Help and Example with no
# project knowledge, and every later refusal printed the same block again.
# Now a refusal shows, in order: the project's reason (`Why:`; or, where the
# project gives none, NAAb's own one sentence on what the check protects,
# labelled as NAAb's), the project's guidance, then the generic help -- and
# within a refusal episode (until the rule is repaired, or ten runs pass
# without it refusing) each of those is shown once: a later refusal shows only
# what is new (guidance sections earlier runs showed are left out and the
# next-best take their place), the generic help shrinks to its first line, and
# when nothing new is left one line says so. Display only: telemetry, the
# reports, the hook and the refusal attestation keep the full message.
#
# Multi-run arms share a project directory; each sits beside the same run in a
# FRESH directory, where the full help must appear.
#
#   HE-00  CONTROL: a first refusal shows the project's Why:, then the full
#          generic Help and Example, Why: above Help
#   HE-01  the second refusal of the same rule repeats neither the Why: nor the
#          generic block (its first Help line only); the third says nothing new
#   HE-01c CONTROL: the second run's program in a fresh project: full help
#   HE-02  guidance escalates: a playbook with two matching sections and
#          max_entries 1 -- run 1 shows one, run 2 the other, run 3 neither
#          and names both in its one line
#   HE-03  an episode ends at a repair: refused, repaired, refused again --
#          the full generic help returns
#   HE-04  no project reason: NAAb's own sentence, labelled as NAAb's, once;
#          HE-04c with a project reason the sentence is not shown
#   HE-05  display only: the second (compact) refusal's telemetry row and
#          JSON report still hold the full message (Help and Example), PINNED
#   HE-06  CONTROL: history.enabled false -- every refusal shows the full help
#   HE-07  `naab-lang init` writes a starting rationale for each check it enables
#          (item 6): an init project's first refusal shows it as Why:
#   HE-08  the help block is recorded by its text: a later refusal of the rule
#          with different facts in its help (must_produce's actual value)
#          shows them in full; HE-08c CONTROL: the identical refusal again is
#          shortened
#
# Kill table (each mutant applied alone, naab-lang and naab-gov rebuilt, this
# suite and test_mcp_findings.sh run; observed 2026-12-10 on the default build):
#   E-M1  refusals shown as before (no refusalDisplay)     -> HE-00 HE-01 HE-02 HE-03 HE-04 HE-05 red (and MF-09)
#   E-M2  nothing counts as shown before                    -> HE-01 HE-02 HE-03 HE-04 HE-05 red (and MF-09)
#   E-M3  guidance ignores the sections shown before        -> HE-01 HE-02 red
#   E-M4  the carry does not record what was shown          -> HE-01 HE-02 HE-03 HE-04 HE-05 red (and MF-09)
#   E-M5  an episode never ends                             -> HE-03 red
#   E-M6  init writes no rationale                          -> HE-07 red
#   G-M1  the help recorded once per rule, not by its text  -> HE-08 red (and
#         test_must_produce_types.sh MP-03, test_dangerous_calls_keyword.sh DK-06)
# On master's engine (`e63bc607`, observed 2026-12-10): HE-00 (Why: below
# Help), HE-01, HE-02, HE-03 (it needs a compact second refusal first), HE-04
# HE-05 (no compact display to compare) and HE-07 fail; the controls HE-01c,
# HE-04c and HE-06 pass on both.
#
# Not covered: the ten-run expiry of an idle entry (kShownForgetRuns; a long
# arm for one constant), advisory warnings (left as they are, by decision:
# fewer repeats of a governance warning is the owner's separate call), and the
# DETECT refusal a NAAb `try` catches (its text is read by the program).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_refhelp_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }

echo "=== test_refusal_help.sh ==="
if [ ! -x "$NAAB" ]; then
    echo "  UNMEASURABLE: naab-lang not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

WHY='Unfinished pricing code reached customers once; finish it before it runs.'
# cfg DIR: no telemetry (the history is kept privately). WHYOFF=1: no rationale;
# PLAY=1: a playbook guidance source, one section per refusal; TEL=1:
# telemetry and a JSON report on; HIST=false: history off.
cfg() {
    local rat=", \"rationale\": \"$WHY\"" guid="" tel="" hist=""
    [ -n "${WHYOFF:-}" ] && rat=""
    [ -n "${PLAY:-}" ] && guid=', "guidance": {"sources": [{"name": "playbook", "type": "file", "path": "playbook.md"}], "rules": [{"on": "violation:code_quality.no_placeholders", "from": "playbook", "to": ["terminal"], "max_entries": 1}]}'
    [ -n "${TEL:-}" ] && tel=', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true}}, "governance": {"report_json": "report.json"}'
    [ -n "${HIST:-}" ] && hist=", \"history\": {\"enabled\": ${HIST}}"
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "code_quality": {"no_placeholders": {"enabled": true, "level": "hard"$rat}}$guid$tel$hist}
EOF
}
play() { cat > "$1/playbook.md" <<'EOF'
# Playbook

## Finishing work instead of leaving placeholders
A placeholder hides unfinished work. Replace the TODO with the real calculation and add a test for it.

## Placeholders in pricing code
Pricing placeholders shipped before: a TODO total of zero reached an invoice. Compute the total from the tax table.
EOF
}
p_todo()  { printf 'fn total_price(items) {\n    // TODO: add tax\n    return 0\n}\n\nmain {\n    print(total_price([1, 2]))\n}\n' > "$1/app.naab"; }
p_fixed() { printf 'fn total_price(items) {\n    let s = 0\n    for x in items { s = s + x }\n    return s\n}\n\nmain {\n    print(total_price([1, 2]))\n}\n' > "$1/app.naab"; }
runp() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" run app.naab 2>/dev/null) || RC=$?; }
has() { grep -qF -- "$2" <<<"$1"; }
cnt() { local n; n=$(grep -cF -- "$2" <<<"$1") || true; echo "${n:-0}"; }
before() { awk -v a="$1" -v b="$2" 'index($0,a)&&!sa{sa=NR} index($0,b)&&!sb{sb=NR} END{exit !(sa&&sb&&sa<sb)}' <<<"$3"; }

# ---- HE-00 / HE-01 / HE-01c ------------------------------------------------------
A="$TEST_TMP/a"; mkdir -p "$A"; cfg "$A"; p_todo "$A"
runp "$A"; R1=$RC; O1=$OUT; runp "$A"; R2=$RC; O2=$OUT; runp "$A"; R3=$RC; O3=$OUT
if [ "$R1" = 3 ] && has "$O1" "Why: $WHY" && has "$O1" '  Help:' && has "$O1" '  Example:' && before 'Why:' '  Help:' "$O1"; then
    pass HE-00 "CONTROL: a first refusal shows the project's reason above the full generic help"
else
    fail HE-00 "the first refusal lacks the reason, the full help, or the order" "rc=$R1 why=$(cnt "$O1" 'Why:') help=$(cnt "$O1" '  Help:')"
fi
if [ "$R2" = 3 ] && [ "$R3" = 3 ] && ! has "$O2" 'Why:' && ! has "$O2" '  Example:' && \
   has "$O2" '  Help: Code must be complete' && has "$O3" 'nothing new since'; then
    pass HE-01 "later refusals of the rule repeat neither the reason nor the generic block; the third says nothing new"
else
    fail HE-01 "a later refusal repeated help, or did not shrink" "rc=$R2/$R3 why2=$(cnt "$O2" 'Why:') example2=$(cnt "$O2" '  Example:') none3=$(cnt "$O3" 'nothing new')"
fi
C="$TEST_TMP/c"; mkdir -p "$C"; cfg "$C"; p_todo "$C"; runp "$C"
if [ "$RC" = 3 ] && has "$OUT" "Why: $WHY" && has "$OUT" '  Example:'; then
    pass HE-01c "CONTROL: the same refusal in a fresh project shows the full help"
else
    fail HE-01c "a fresh project's first refusal was compact" "rc=$RC"
fi

# ---- HE-02 guidance escalates ------------------------------------------------------
G="$TEST_TMP/g"; mkdir -p "$G"; PLAY=1 cfg "$G"; play "$G"; p_todo "$G"
runp "$G"; G1=$OUT; runp "$G"; G2=$OUT; runp "$G"; G3=$OUT
S1='Finishing work instead of leaving placeholders'; S2='Placeholders in pricing code'
g1a=$(cnt "$G1" "> $S1"); g1b=$(cnt "$G1" "> $S2"); g2a=$(cnt "$G2" "> $S1"); g2b=$(cnt "$G2" "> $S2")
if [ $((g1a + g1b)) = 1 ] && [ $((g2a + g2b)) = 1 ] && [ "$g1a" != "$g2a" ] && \
   ! has "$G3" 'Project guidance (playbook' && has "$G3" 'nothing new since' && has "$G3" "$S1" && has "$G3" "$S2"; then
    pass HE-02 "guidance grows with need: one section, then the other, then a line naming both"
else
    fail HE-02 "guidance repeated a section or did not move on" "run1=$g1a/$g1b run2=$g2a/$g2b run3-guidance=$(cnt "$G3" 'Project guidance (playbook')"
fi

# ---- HE-03 an episode ends at a repair -----------------------------------------------
E="$TEST_TMP/e"; mkdir -p "$E"; cfg "$E"; p_todo "$E"; runp "$E"; runp "$E"; E2=$OUT
p_fixed "$E"; runp "$E"; EF=$RC; p_todo "$E"; runp "$E"; E4=$RC; E4O=$OUT
if ! has "$E2" '  Example:' && [ "$EF" = 0 ] && [ "$E4" = 3 ] && has "$E4O" '  Example:' && has "$E4O" "Why: $WHY"; then
    pass HE-03 "after a repair the next refusal of the rule starts afresh with the full help"
else
    fail HE-03 "the episode did not end at the repair" "compact2=$(has "$E2" '  Example:' && echo no || echo yes) rc=$EF/$E4 example4=$(cnt "$E4O" '  Example:')"
fi

# ---- HE-04 / HE-04c NAAb's own sentence ---------------------------------------------------
N="$TEST_TMP/n"; mkdir -p "$N"; WHYOFF=1 cfg "$N"; p_todo "$N"; runp "$N"; N1=$OUT; runp "$N"; N2=$OUT
LBL="What this check protects (NAAb's own words; the project gives no reason for it): A placeholder"
if has "$N1" "$LBL" && ! has "$N1" 'Why:' && ! has "$N2" 'What this check protects'; then
    pass HE-04 "with no project reason NAAb's own sentence is shown, labelled as NAAb's, once"
else
    fail HE-04 "NAAb's sentence missing, mislabelled or repeated" "first=$(cnt "$N1" 'What this check protects') second=$(cnt "$N2" 'What this check protects')"
fi
if has "$O1" "Why: $WHY" && ! has "$O1" 'What this check protects'; then
    pass HE-04c "CONTROL: with a project reason NAAb's sentence is not shown"
else
    fail HE-04c "NAAb's sentence was shown beside the project's reason"
fi

# ---- HE-05 display only ----------------------------------------------------------------------
T="$TEST_TMP/t"; mkdir -p "$T"; TEL=1 cfg "$T"; p_todo "$T"; runp "$T"; runp "$T"; T2=$OUT
ROWS=$(grep -cF 'Example:' "$T/tele.jsonl" 2>/dev/null) || true
if ! has "$T2" '  Example:' && [ "${ROWS:-0}" -ge 2 ] && grep -qF 'Example:' "$T/report.json" 2>/dev/null; then
    pass HE-05 "the compact refusal's telemetry row and report keep the full message (pinned)"
else
    fail HE-05 "the records lost the full message, or the display was not compact" "rows-with-example=${ROWS:-0} report=$([ -f "$T/report.json" ] && echo yes || echo no)"
fi

# ---- HE-06 history off ---------------------------------------------------------------------------
H="$TEST_TMP/h"; mkdir -p "$H"; HIST=false cfg "$H"; p_todo "$H"; runp "$H"; runp "$H"
if [ "$RC" = 3 ] && has "$OUT" "Why: $WHY" && has "$OUT" '  Example:'; then
    pass HE-06 "CONTROL: with history off every refusal shows the full help"
else
    fail HE-06 "a refusal shrank with no memory to shrink it" "rc=$RC"
fi

# ---- HE-07 init writes a reason for each check it enables (item 6) ------------------------------
I="$TEST_TMP/i"; mkdir -p "$I"; (cd "$I" && "$NAAB" init --governance-preset standard >/dev/null 2>&1); p_todo "$I"; runp "$I"
if [ "$RC" = 3 ] && has "$OUT" 'Why: A placeholder (TODO, FIXME, ...) makes code look finished' && \
   ! has "$OUT" 'What this check protects'; then
    pass HE-07 "an init project's refusal shows the reason init wrote, as the project's Why:"
else
    fail HE-07 "init wrote no reason, or the refusal did not show it" "rc=$RC why=$(cnt "$OUT" 'Why:')"
fi

# ---- HE-08 / HE-08c the help block is recorded by its text -----------------------------------
# For some checks the help block carries facts about THIS refusal -- must_produce
# puts the input, expected and actual values there. A later refusal of the same
# rule with different facts shows them in full; only an identical block is
# shortened. (The first build recorded the help once per rule and dropped them:
# test_must_produce_types.sh MP-03 and test_dangerous_calls_keyword.sh DK-06.)
G="$TEST_TMP/g"; mkdir -p "$G"
printf '%s\n' '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},' \
    ' "contracts": {"level": "hard", "functions": {"label": {"must_produce": [{"args": [1], "expect": "fine"}]}}}}' > "$G/govern.json"
p_label() { printf 'fn label(x) {\n    return "%s"\n}\nmain {\n    print(label(1))\n}\n' "$2" > "$1/app.naab"; }
p_label "$G" first_wrong; runp "$G"; R1=$RC; O1=$OUT
p_label "$G" second_wrong; runp "$G"; R2=$RC; O2=$OUT
p_label "$G" second_wrong; runp "$G"; R3=$RC; O3=$OUT
if [ "$R1" = 3 ] && [ "$R2" = 3 ] && has "$O1" 'Got: first_wrong' && has "$O2" 'Got: second_wrong'; then
    pass HE-08 "a later refusal of the rule with different facts in its help shows them in full"
else
    fail HE-08 "the second refusal's own facts were cut" "rc=$R1/$R2 got1=$(cnt "$O1" 'Got:') got2=$(cnt "$O2" 'Got:')"
fi
# A must_produce refusal records no line, so its history fact names the file only
# (it read "line 0" in the first build).
if [ "$R3" = 3 ] && ! has "$O3" 'Got: second_wrong' && has "$O3" 'Earlier runs showed' && ! has "$O3" 'line 0)'; then
    pass HE-08c "CONTROL: the identical refusal again is shortened (its facts were shown before)"
else
    fail HE-08c "an identical repeat was not shortened; HE-08 does not show the hash decides" "rc=$R3 got=$(cnt "$O3" 'Got:')"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
