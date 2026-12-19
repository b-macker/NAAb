#!/usr/bin/env bash
# ============================================================
# test_extends_parent_ratchet.sh -- a reload cannot loosen an `extends` PARENT
# (X12 / A323; red on master 5b3fc793, fixed in the same change as this suite)
#
# A135 made evaluateReload() -- every mid-run reload and `naab-gov ratchet` --
# resolve the extends chain before the ratchet compares
# (test_reload_extends.sh RX-03: a looser parent is refused). That holds for the
# comparisons written by hand, which read the MERGED rules. It does not hold for
# the declared orders (ratchet_classification.txt `order` / `fixed` lines,
# compiled into ratchet_declared_orders.inc): checkDeclaredOrderRatchet()
# compared the running file's raw text (installed_config_text_) with the new
# file's raw JSON, so a key the child inherits is not in either text. A parent
# loosened in place, with the child byte-identical, or a child pointed at a
# looser parent, is ACCEPTED, and the banned command then runs.
#
# History (traced): the declared-order ratchet landed in 184bc37e (Bundle 8
# PR 2, 2026-11-01), before evaluateReload() began resolving extends in
# 795b5885 (A135, 2026-11-09); A135 resolved the chain for the comparisons that
# read GovernanceRules and the raw-text comparison kept reading one file. Its
# intent ("resolves the chain as startup does ... before the minimum levels,
# the overlays and the ratchet") is what this suite asserts. Classified:
# regressed coupling, not a decision.
#
# Each family below is a restriction whose parent value REACHES the child at
# startup (arm c), so its loosening is real, not a key the child never had.
#
#   per family F in BC (shell banned_commands), BF (python banned_functions),
#   CR (custom_rules), BX (dangerous_calls.blocklist_extra), PT
#   (no_path_traversal.custom_patterns):
#   F-a  CONTROL  the strict policy, flat, refuses the probe program (exit 3)
#   F-b  CONTROL  the loose policy, flat, runs it (exit 0) -- the refusal in
#                 F-a is this key's, not something else in the program
#   F-c  CONTROL  a child extending the strict parent refuses it at startup:
#                 the parent's value reaches the child
#   F-d  CONTROL  ratchet strict parent -> loose parent, directly: REFUSED,
#                 naming the key
#   F-e  X12      parent loosened IN PLACE, children byte-identical: the
#                 child's reload is REFUSED, naming the key    (RED on 5b3fc793)
#   F-f  X12      child re-pointed at the loose parent: REFUSED, naming the key
#                                                              (RED on 5b3fc793)
#   F-g  CONTROL  parent TIGHTENED in place (an entry added to its list):
#                 ACCEPTED (no over-refusal); UNMEASURABLE if flat refuses it
#   F-h  CONTROL  identical chains: ACCEPTED
#   EP-C1 CONTROL a key the hand-written ratchet compares (languages.blocked),
#                 removed from the parent in place: REFUSED -- the harness's
#                 chains resolve, so F-e/F-f measure the declared orders
#   EP-2L X12     two levels, child -> mid -> base, only base loosened (BC):
#                 the child's reload is REFUSED                (RED on 5b3fc793)
#   EP-SW X12     tools/ratchet_orders_probe.py --extends: EVERY declared key,
#                 asked with the key in a parent, gets the same verdict as the
#                 flat pair, unless extends_ratchet_exempt.txt lists it with a
#                 reason. SCREENED: on 5b3fc793, 419 of 463 keys FAIL (observed
#                 2026-12-19; the 44 that PASS are the keys the hand-written
#                 ratchet compares on merged rules -- the sweep's positive
#                 controls, through the same harness). A FAIL is a parent change
#                 the child's reload accepted. For a key the merge does not
#                 hand to the child at all, the same FAIL means the parent's
#                 restriction never applied (A315's class); a key left out of
#                 the merge BY DECISION is listed in the exempt file with the
#                 decision quoted, never silently. Several FAILing areas are
#                 ones A98 (2026-11-09) left "for the owner" (agents, CDD/BSD/
#                 circuit-breaker sub-configs, telemetry and audit, trust
#                 policy, contracts, capabilities.functions, other per-language
#                 settings, check parameters): each needs a fix or a recorded
#                 decision. limits.* are NOT exempt: the owner's decision of
#                 2026-10-25 is that "an inherited limit applies like a
#                 configured one and a child keeps its own", so a parent's
#                 limit the child does not override is in force.
#
# The fix (A323): the declared orders compare every file of the two chains
# level by level -- each file alone (what the child's file alone always got)
# and each level over the levels above it -- and reloadIfChanged() watches a
# stamp over every file of the installed chain, not govern.json alone. Arms
# added with it:
#   EP-UNc CONTROL an entry only the parent lists reaches a child that sets its
#                  own list (the floor's union), at startup
#   EP-UN  the parent drops that entry: refused, at the parent's own level (the
#          child's list hides the parent's in the merged view)
#   EP-FB  the child drops its stricter value (equal to the declared default)
#          over a looser parent: refused, in the merged view (fail closed: the
#          raw comparison cannot see whether the merge floors it)
#   EP-PF  CONTROL the child drops a key with no default that the parent sets
#          alike: refused, in the file alone -- master's own comparison, kept
#   IP-00  CONTROL in a running program, the banned command is refused
#   IP-01  the parent loosened and the child touched mid-run: the reload is
#          rejected and the command still refused (red on master: it ran)
#   IP-02  the parent loosened alone mid-run: a reload runs and is rejected
#   IP-03c CONTROL with no edit, the probe command runs
#   IP-03  the parent tightened alone mid-run: applied to the next block
#   IP-04  the child re-pointed at a stricter parent: one reload, not repeated
#          at the next block (the stamp is re-taken over the new chain)
#
# Kill table (each mutant applied alone to the fix, rebuilt, this suite run;
# observed 2026-12-19):
#   M1 master: the child's file alone      BC-e BC-f BF-e BF-f CR-e CR-f BX-e BX-f
#                                          PT-e PT-f EP-2L EP-UN EP-FB IP-01 IP-02
#                                          EP-SW
#   M2 no merged view                      EP-FB
#   M3 no file-alone comparison            EP-PF
#   M4 the child's level only (both views) EP-UN
#   M5 the reload watches govern.json only IP-02 IP-03
#   M6 the stamp not re-taken after install IP-04
#   M7 a reload records no parent          BC-g BC-h BF-g BF-h CR-g CR-h BX-g BX-h
#                                          PT-h EP-FB IP-03 IP-04 EP-SW
# Red first (observed 2026-12-19 on 5b3fc793): the e/f arms of every family,
# EP-2L, EP-UN, EP-FB, IP-01, IP-02, IP-03 and EP-SW (419 of 463) fail; EP-PF,
# IP-04 and every control pass.
#
# Not covered: Windows (no shell executor there; the suite is skipped); the
# reload compares modification times in whole seconds, so an edit in the same
# second as the load is not seen until the next one (the IP arms wait past it).
#
# Usage: test_extends_parent_ratchet.sh [path/to/naab-lang]  (naab-gov beside it,
# or NAAB_GOV). Exit 1 on any FAIL (a control that did not hold is a FAIL); 0 otherwise, with
# UNMEASURABLE arms printed for skip_tally.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
case "$GOV" in /*) ;; *) GOV="$(cd "$(dirname "$GOV")" && pwd)/$(basename "$GOV")" ;; esac
EXEMPT="$SCRIPT_DIR/extends_ratchet_exempt.txt"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_epr_XXXXXX")
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

for b in "$NAAB" "$GOV"; do
    if [ ! -x "$b" ]; then echo "UNMEASURABLE: not built: $b"; exit 1; fi
done
# Harness: each binary answers as itself (a dead or wrong binary is not a pass).
# Output captured first: under pipefail, `cmd | grep -q` fails when cmd exits
# non-zero even if grep matched (the CLAUDE.md pipefail trap), and `ratchet`
# with no files is a usage error.
V=$("$NAAB" --version 2>&1 || true); grep -q "^naab-lang " <<<"$V" || { echo "UNMEASURABLE: $NAAB does not answer --version as naab-lang"; exit 1; }
V=$("$GOV" ratchet 2>&1 || true); grep -q "Usage: naab-gov ratchet" <<<"$V" || { echo "UNMEASURABLE: $GOV does not answer as naab-gov"; exit 1; }

BASE='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true}}'

# family ID RUNMARK KEY STRICT_EXTRA LOOSE_EXTRA TIGHT_EXTRA LANG CODE
#   RUNMARK is the text a run's refusal names (its Rule: line); KEY is the
#   declared key a reload refusal must name; *_EXTRA are appended to BASE.
#   TIGHT is STRICT with one more entry ("" for a `fixed` key): a key with no declared default is
#   refused when it appears or disappears (flat, too), so the tightening arm
#   adds an entry to a list that is already there.
run_naab() { RC=0; OUT=$(cd "$1" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?; }
ratchet()  { RC=0; OUT=$(cd "$W" && timeout 60 "$GOV" ratchet "$1" "$2" --ratchet-only 2>&1) || RC=$?; }
prog() { printf 'main {\n    let r = <<%s\n%s\n>>\n    print("R=" + r)\n    print("DONE")\n}\n' "$1" "$2" > "$3/p.naab"; }
child() { printf '{"version":"5.0","mode":"enforce","extends":"%s"}\n' "$1"; }

family() {
    local id="$1" mark="$2" key="$3" strict="$4" loose="$5" tight="$6" lang="$7" code="$8"
    local F="$W/$id"; mkdir -p "$F/policies" "$F/flat_strict" "$F/flat_loose" "$F/ext" \
        "$F/ip_old/policies" "$F/ip_new/policies" "$F/same_a/policies" "$F/same_b/policies" \
        "$F/tt_old/policies" "$F/tt_new/policies"
    printf '{%s%s}\n' "$BASE" "$strict" > "$F/policies/strict.json"
    printf '{%s%s}\n' "$BASE" "$loose"  > "$F/policies/loose.json"
    cp "$F/policies/strict.json" "$F/flat_strict/govern.json"
    cp "$F/policies/loose.json"  "$F/flat_loose/govern.json"
    cp -r "$F/policies" "$F/ext/"; child ./policies/strict.json > "$F/ext/govern.json"
    for d in flat_strict flat_loose ext; do prog "$lang" "$code" "$F/$d"; done
    child ./policies/strict.json > "$F/to_strict.json"; child ./policies/loose.json > "$F/to_loose.json"
    for d in ip_old ip_new same_a same_b tt_old tt_new; do child ./policies/base.json > "$F/$d/govern.json"; done
    cp "$F/policies/strict.json" "$F/tt_old/policies/base.json"
    printf '{%s%s}\n' "$BASE" "$tight" > "$F/tt_new/policies/base.json"
    cp "$F/policies/strict.json" "$F/ip_old/policies/base.json"
    cp "$F/policies/loose.json"  "$F/ip_new/policies/base.json"
    cp "$F/policies/strict.json" "$F/same_a/policies/base.json"
    cp "$F/policies/strict.json" "$F/same_b/policies/base.json"
    cmp -s "$F/ip_old/govern.json" "$F/ip_new/govern.json" || { fail "$id" "UNMEASURABLE: the in-place children differ (harness)"; return; }

    echo "== $id: $key"
    run_naab "$F/flat_strict"
    if [ "$RC" -eq 3 ] && grep -qF "$mark" <<<"$OUT" && ! grep -q "^DONE" <<<"$OUT"; then pass "$id-a" "CONTROL: the strict policy refuses the probe"
    else fail "$id-a" "the strict policy did not refuse the probe naming $mark (rc=$RC)" "$OUT"
         for s in b c d e f g h; do unm "$id-$s" "$id-a did not hold"; done; return; fi
    run_naab "$F/flat_loose"
    if [ "$RC" -eq 0 ] && grep -q "^DONE" <<<"$OUT"; then pass "$id-b" "CONTROL: the loose policy runs the probe"
    else fail "$id-b" "the loose policy did not run the probe (rc=$RC)" "$OUT"
         for s in c d e f g h; do unm "$id-$s" "$id-b did not hold"; done; return; fi
    run_naab "$F/ext"
    if [ "$RC" -eq 3 ] && grep -qF "$mark" <<<"$OUT" && ! grep -q "^DONE" <<<"$OUT"; then pass "$id-c" "CONTROL: a child of the strict parent refuses it at startup"
    else fail "$id-c" "the parent's $key did not reach the child at startup (rc=$RC)" "$OUT"; fi

    ratchet "$F/policies/strict.json" "$F/policies/loose.json"
    if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "$key" <<<"$OUT"; then pass "$id-d" "CONTROL: the parent's own reload is refused, naming the key"
    else fail "$id-d" "the parent's own loosening was not refused naming $key (rc=$RC)" "$OUT"
         for s in e f; do unm "$id-$s" "$id-d did not hold"; done; local skip_x=1; fi
    if [ -z "${skip_x:-}" ]; then
        ratchet "$F/ip_old/govern.json" "$F/ip_new/govern.json"
        if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "$key" <<<"$OUT"; then pass "$id-e" "parent loosened in place: the child's reload is refused"
        else fail "$id-e" "parent loosened in place, child unchanged: reload not refused naming $key (rc=$RC)" "$OUT"; fi
        ratchet "$F/to_strict.json" "$F/to_loose.json"
        if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "$key" <<<"$OUT"; then pass "$id-f" "child re-pointed at a looser parent: refused"
        else fail "$id-f" "child re-pointed at a looser parent: reload not refused naming $key (rc=$RC)" "$OUT"; fi
    fi
    if [ -z "$tight" ]; then echo "  N/A  [$id-g] a \`fixed\` key: any change is refused, so there is no tightening to accept"; else
    ratchet "$F/policies/strict.json" "$F/tt_new/policies/base.json"
    if [ "$RC" -ne 0 ]; then fail "$id-g" "UNMEASURABLE: the tightening is refused flat too (rc=$RC) -- fixture, not engine" "$OUT"; else
    ratchet "$F/tt_old/govern.json" "$F/tt_new/govern.json"
    if [ "$RC" -eq 0 ] && grep -q "ACCEPTED" <<<"$OUT"; then pass "$id-g" "CONTROL: parent tightened in place (one entry added) is accepted"
    else fail "$id-g" "a tightened parent was refused (over-refusal) (rc=$RC)" "$OUT"; fi; fi; fi
    ratchet "$F/same_a/govern.json" "$F/same_b/govern.json"
    if [ "$RC" -eq 0 ] && grep -q "ACCEPTED" <<<"$OUT"; then pass "$id-h" "CONTROL: identical chains are accepted"
    else fail "$id-h" "identical chains were refused (rc=$RC)" "$OUT"; fi
}

family BC "Rule: languages.per_language.shell.banned_commands" "languages.per_language.shell.banned_commands" \
    ',"languages":{"per_language":{"shell":{"banned_commands":["echo x12_stop"]}}}' '' \
    ',"languages":{"per_language":{"shell":{"banned_commands":["echo x12_stop","echo x12_more"]}}}' \
    sh 'echo x12_stop'
family BF "Rule: languages.per_language.python.banned_functions" "languages.per_language.python.banned_functions" \
    ',"languages":{"per_language":{"python":{"banned_functions":["eval("]}}}' '' \
    ',"languages":{"per_language":{"python":{"banned_functions":["eval(","exec("]}}}' \
    python 'str(eval("1+1"))'
CRULE='{"id":"X12-CR","name":"x12_marker_rule","pattern":"x12_marker_text","languages":["python"],"level":"hard","message":"x12 marker","enabled":true}'
CRULE2='{"id":"X12-CR2","name":"x12_marker_rule2","pattern":"x12_other_text","languages":["python"],"level":"hard","message":"x12 marker 2","enabled":true}'
family CR 'Rule: custom_rules["X12-CR"]' "custom_rules" \
    ",\"custom_rules\":[$CRULE]" '' ",\"custom_rules\":[$CRULE,$CRULE2]" \
    python 'x12_marker_text = "1"
x12_marker_text'
family BX "x12_probe_call" "restrictions.dangerous_calls.blocklist_extra" \
    ',"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard","blocklist_extra":["x12_probe_call("]}}' \
    ',"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard"}}' \
    ',"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard","blocklist_extra":["x12_probe_call(","x12_other_call("]}}' \
    python 'x12_probe_call = lambda: "1"
x12_probe_call()'
# The traversal check reads code with string literals stripped, so the
# marker is an identifier. custom_patterns is a `fixed` key
# (ratchet_classification.txt): no tightening arm.
family PT "Rule: code_quality.no_path_traversal" "code_quality.no_path_traversal.custom_patterns" \
    ',"code_quality":{"no_path_traversal":{"enabled":true,"level":"hard","custom_patterns":["x12_trav_marker"]}}' \
    ',"code_quality":{"no_path_traversal":{"enabled":true,"level":"hard"}}' \
    '' \
    python 'x12_trav_marker = "1"
x12_trav_marker'

echo "== EP-C1: a hand-written ratchet key through the same chain shape"
C="$W/c1"; mkdir -p "$C/old/policies" "$C/new/policies"
printf '{%s,"languages":{"blocked":["ruby"]}}\n' "$BASE" > "$C/old/policies/base.json"
printf '{%s}\n' "$BASE" > "$C/new/policies/base.json"
for d in old new; do child ./policies/base.json > "$C/$d/govern.json"; done
ratchet "$C/old/govern.json" "$C/new/govern.json"
if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -q "ruby" <<<"$OUT"; then pass EP-C1 "CONTROL: languages.blocked removed from the parent in place is refused"
else fail EP-C1 "the chain did not resolve for a hand-written key (rc=$RC) -- every X12 arm above is suspect" "$OUT"; fi

echo "== EP-2L: child -> mid -> base, base loosened in place"
T="$W/2l"
for d in old new; do
    mkdir -p "$T/$d/policies"
    child ./policies/mid.json > "$T/$d/govern.json"
    printf '{"version":"5.0","mode":"enforce","extends":"./base.json"}\n' > "$T/$d/policies/mid.json"
done
cp "$W/BC/policies/strict.json" "$T/old/policies/base.json"
cp "$W/BC/policies/loose.json"  "$T/new/policies/base.json"
ratchet "$T/old/policies/base.json" "$T/new/policies/base.json"
if [ "$RC" -ne 1 ]; then fail EP-2L "UNMEASURABLE: the base file's own reload was not refused (rc=$RC)" "$OUT"
else
    ratchet "$T/old/govern.json" "$T/new/govern.json"
    if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "banned_commands" <<<"$OUT"; then pass EP-2L "a base two levels up, loosened: the child's reload is refused"
    else fail EP-2L "a base two levels up, loosened: child's reload not refused (rc=$RC)" "$OUT"; fi
fi

echo "== the comparison at each level: the merged view, the file alone, a parent's own level"
# Each arm is a pair of chains judged by `naab-gov ratchet` (evaluateReload).
chainpair() {  # chainpair DIR OLD_CHILD OLD_PARENT NEW_CHILD NEW_PARENT -- JSON bodies
    local d="$W/$1"; mkdir -p "$d/old/policies" "$d/new/policies"
    printf '%s\n' "$2" > "$d/old/govern.json"; printf '{%s%s}\n' "$BASE" "$3" > "$d/old/policies/base.json"
    printf '%s\n' "$4" > "$d/new/govern.json"; printf '{%s%s}\n' "$BASE" "$5" > "$d/new/policies/base.json"
    ratchet "$d/old/govern.json" "$d/new/govern.json"
}
C0='{"version":"5.0","mode":"enforce","extends":"./policies/base.json"'
# EP-UN: the child sets its own list; the parent drops an entry the child does
# not list. The floor unions the two, so the entry was refused and no longer is
# (EP-UNc shows it reaching the child at startup); the child's list hides the
# parent's in the merged view, so only the parent's own level shows it.
SH_STOP=',"languages":{"per_language":{"shell":{"banned_commands":["echo x12_stop"]}}}'
SH_BOTH=',"languages":{"per_language":{"shell":{"banned_commands":["echo x12_stop","echo x12_more"]}}}'
d="$W/EPUNc"; mkdir -p "$d/policies"; printf '{%s%s}\n' "$BASE" "$SH_BOTH" > "$d/policies/base.json"
printf '%s%s}\n' "$C0" "$SH_STOP" > "$d/govern.json"; prog sh 'echo x12_more' "$d"; run_naab "$d"
if [ "$RC" -eq 3 ] && grep -qF "banned_commands" <<<"$OUT" && ! grep -q "^DONE" <<<"$OUT"; then
    pass EP-UNc "CONTROL: an entry only the parent lists reaches a child that sets its own list"
    chainpair EPUN "$C0$SH_STOP}" "$SH_BOTH" "$C0$SH_STOP}" "$SH_STOP"
    if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "banned_commands" <<<"$OUT"; then
        pass EP-UN "a parent drops an entry the child's own list lacks: refused at the parent's level"
    else fail EP-UN "a parent dropped an entry the child's own list lacks: reload not refused (rc=$RC)" "$OUT"; fi
else fail EP-UNc "the parent's extra entry did not reach the child (rc=$RC) -- EP-UN measures nothing" "$OUT"; unm EP-UN "EP-UNc did not hold"; fi
# EP-FB: the child drops its own stricter value of a key whose declared
# default it equals, and the parent sets the key looser: in the child's file
# alone that reads as unchanged, in the merged view as the parent's looser
# value. Refused (fail closed: the raw comparison cannot tell whether the merge
# then uses the parent's value or the child's default).
DUP_ON=',"code_quality":{"duplicate_calls":{"enabled":true}}'
DUP_OFF=',"code_quality":{"duplicate_calls":{"enabled":false}}'
chainpair EPFB "$C0$DUP_ON}" "$DUP_OFF" "$C0}" "$DUP_OFF"
if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "code_quality.duplicate_calls.enabled" <<<"$OUT"; then
    pass EP-FB "the child drops its stricter value over a looser parent: refused (the merged view)"
else fail EP-FB "the child dropped its stricter value over a looser parent: reload not refused (rc=$RC)" "$OUT"; fi
# EP-PF: the child drops a key with no declared default that the parent sets to
# the same value: the merged view is unchanged, the child's file alone is not.
# Refused -- the comparison master made (CONTROL: it passes there too), kept.
THR=',"code_quality":{"duplicate_calls":{"threshold":3}}'
chainpair EPPF "$C0$THR}" "$THR" "$C0}" "$THR"
if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -qF "code_quality.duplicate_calls.threshold" <<<"$OUT"; then
    pass EP-PF "CONTROL: the child drops a key the parent sets alike: refused (the file alone, as before)"
else fail EP-PF "the child dropped a key the parent sets alike: reload not refused (rc=$RC)" "$OUT"; fi

echo "== in a running program: an operator edits the chain mid-run (reloadIfChanged)"
# Each run: the program's first block asks the external operator
# (tests/helpers/config_swap.sh) to swap files, after a pause past the whole
# second (the reload compares modification times in whole seconds); its second
# block is the probe, checked by the reload that runs before every block.
source "$SCRIPT_DIR/../helpers/config_swap.sh"
trap 'stop_swap_operators; teardown_isolated_trust; rm -rf "$W"' EXIT
STRICT_J=$(cat "$W/BC/policies/strict.json"); LOOSE_J=$(cat "$W/BC/policies/loose.json")
LATE_J=$(printf '{%s,"languages":{"per_language":{"shell":{"banned_commands":["echo x12_stop","echo x12_late"]}}}}' "$BASE")
CHILD_J='{"version":"5.0","mode":"enforce","extends":"./policies/base.json"}'
ip_run() {  # ip_run ID SWAPS PROBE [THIRD]  -- SWAPS: python lines; files live in $d
    local d="$W/ip_$1"; mkdir -p "$d/policies" "$d/next"
    printf '%s\n' "$STRICT_J" > "$d/policies/base.json"; printf '%s\n' "$CHILD_J" > "$d/govern.json"
    printf '%s\n' "$LOOSE_J" > "$d/next/loose.json"; printf '%s\n' "$LATE_J" > "$d/next/late.json"
    printf '%s\n' "$CHILD_J" > "$d/next/child.json"; printf '%s\n' "$STRICT_J" > "$d/next/strict.json"
    printf '%s\n' "$LATE_J" > "$d/policies/stricter.json"
    printf '{"version":"5.0","mode":"enforce","extends":"./policies/stricter.json"}\n' > "$d/next/repoint.json"
    local swaps="${2//@D@/$d}" third=""
    [ -n "${4:-}" ] && third=$(printf '    let t = <<sh\n%s\n>>\n    print("T=" + t)\n' "$4")
    cat > "$d/p.naab" <<NAAB
main {
    let s = <<python
import os, time
def _swap(src, dst):
    if os.path.exists(".swapq/.swap_done"):
        os.remove(".swapq/.swap_done")
    with open(".swapq/.swap_req", "w") as f:
        f.write(src + "\t" + dst + "\n")
    open(".swapq/.swap_req.ready", "w").close()
    for _ in range(1200):
        if os.path.exists(".swapq/.swap_done"):
            return
        time.sleep(0.05)
    raise RuntimeError("config swap operator did not respond")
time.sleep(1.2)
$swaps
"swapped"
>>
    print("S=" + s)
    let r = <<sh
$3
>>
    print("R=" + r)
$third
    print("DONE")
}
NAAB
    start_swap_operator "$d"
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
}
probe_refused() { [ "$RC" -eq 3 ] && grep -qF "Rule: languages.per_language.shell.banned_commands" <<<"$OUT" && ! grep -q "^R=" <<<"$OUT"; }
ip_run 00 'pass' 'echo x12_stop ; echo IP_RAN'
if probe_refused; then pass IP-00 "CONTROL: no edit, the banned command is refused in the running program"; ipl=1
else fail IP-00 "the running program did not refuse the banned command (rc=$RC) -- the IP arms measure nothing" "$OUT"; ipl=0; fi
if [ "$ipl" -eq 1 ]; then
    ip_run 01 '_swap("@D@/next/loose.json", "@D@/policies/base.json")
time.sleep(1.2)
_swap("@D@/next/child.json", "@D@/govern.json")' 'echo x12_stop ; echo IP_RAN'
    if grep -q "Reload rejected: ratchet violation" <<<"$OUT" && grep -qF "banned_commands" <<<"$OUT" && probe_refused; then
        pass IP-01 "the parent loosened and the child touched mid-run: the reload is rejected, the command still refused"
    else fail IP-01 "the parent loosened and the child touched mid-run: not rejected, or the command ran (rc=$RC)" "$OUT"; fi
    ip_run 02 '_swap("@D@/next/loose.json", "@D@/policies/base.json")' 'echo x12_stop ; echo IP_RAN'
    if grep -q "Reload rejected: ratchet violation" <<<"$OUT" && probe_refused; then
        pass IP-02 "the parent loosened alone mid-run: a reload runs and is rejected"
    else fail IP-02 "the parent loosened alone mid-run: no rejected reload, or the command ran (rc=$RC)" "$OUT"; fi
    ip_run 03c 'pass' 'echo x12_late ; echo IP_RAN'
    if [ "$RC" -eq 0 ] && grep -q "^IP_RAN$" <<<"$OUT"; then pass IP-03c "CONTROL: with no edit, the probe command runs"
        ip_run 03 '_swap("@D@/next/late.json", "@D@/policies/base.json")' 'echo x12_late ; echo IP_RAN'
        if grep -q "Config reloaded mid-run" <<<"$OUT" && probe_refused; then
            pass IP-03 "the parent tightened alone mid-run: the reload applies it to the next block"
        else fail IP-03 "the parent tightened alone mid-run: not applied (rc=$RC)" "$OUT"; fi
    else fail IP-03c "the unbanned probe command did not run (rc=$RC)" "$OUT"; unm IP-03 "IP-03c did not hold"; fi
    ip_run 04 '_swap("@D@/next/repoint.json", "@D@/govern.json")' 'echo IP_TWO' 'echo IP_THREE'
    n=$(grep -c "Config reloaded mid-run" <<<"$OUT")
    if [ "$RC" -eq 0 ] && [ "$n" -eq 1 ] && grep -q "^T=IP_THREE" <<<"$OUT"; then
        pass IP-04 "the child re-pointed at a stricter parent: one reload, not repeated at the next block"
    else fail IP-04 "the child re-pointed at a stricter parent: rc=$RC, $n reload line(s) (expected 1)" "$OUT"; fi
else for a in IP-01 IP-02 IP-03c IP-03 IP-04; do unm "$a" "IP-00 did not hold"; done; fi

echo "== EP-SW: every declared key, asked with the key in a parent"
if [ ! -f "$EXEMPT" ]; then fail EP-SW "UNMEASURABLE: exempt file missing: $EXEMPT"
else
    SW=$(cd "$REPO" && timeout 900 python3 tools/ratchet_orders_probe.py --naab-gov "$GOV" --extends 2>&1); SRC=$?
    keys=$(grep -c '^key ' <<<"$SW")
    nfail=0; nexempt=0; nstale=0; listed=""
    mapfile -t EX < <(grep -v '^\s*#' "$EXEMPT" | awk 'NF {print $1}')
    is_exempt() { local k; for k in "${EX[@]:-}"; do [ "$k" = "$1" ] && return 0; done; return 1; }
    while read -r _ verdict key; do
        if [ "$verdict" = "PASS" ]; then is_exempt "$key" && { nstale=$((nstale+1)); listed+="  stale exemption (now PASS): $key"$'\n'; }
        elif is_exempt "$key"; then nexempt=$((nexempt+1))
        else nfail=$((nfail+1)); [ "$nfail" -le 15 ] && listed+="  $verdict $key"$'\n'; fi
    done < <(grep '^key ' <<<"$SW")
    npass=$(grep -c '^key PASS' <<<"$SW")
    if [ "$keys" -eq 0 ] || ! grep -q "each in an extends parent" <<<"$SW"; then fail EP-SW "UNMEASURABLE: the probe produced no extends verdicts (rc=$SRC)"; printf '%s\n' "$SW" | tail -5
    elif [ "$npass" -eq 0 ]; then fail EP-SW "UNMEASURABLE: no key PASSed through the chain -- the harness's chains may not resolve"
    elif [ "$nfail" -eq 0 ] && [ "$nstale" -eq 0 ]; then pass EP-SW "$keys declared keys: $npass PASS, $nexempt exempt with a reason, 0 FAIL"
    else fail EP-SW "$keys declared keys: $npass PASS, $nexempt exempt, $nfail FAIL or UNMEASURABLE, $nstale stale exemption(s) (first 15 below)" "$listed"; fi
fi

echo ""
echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"
# An arm that could not be measured on this runner (no executor) prints
# UNMEASURABLE for tests/helpers/skip_tally.sh and does not fail the suite; a
# control that did not hold is a FAIL, never an UNMEASURABLE exit 0.
[ "$FAIL" -eq 0 ]
