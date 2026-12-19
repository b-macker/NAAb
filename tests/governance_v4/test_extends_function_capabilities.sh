#!/usr/bin/env bash
# ============================================================
# test_extends_function_capabilities.sh -- an `extends` child keeps its
# parent's capabilities.functions (X15 / A324; red on master 5b3fc793, fixed in
# the same change as this suite)
#
# A parent that denies a function an action (capabilities.functions, the third
# rung of the scope ladder) loses that denial in every child: mergeRules() and
# applyExtendsFloor() copy capability settings one field at a time and neither
# names capabilities.functions or capabilities.functions_level. Observed
# 2026-12-19 on 5b3fc793 (this suite): with the policy flat, pure_fn's
# file.read is refused (exit 3); with the same policy as the parent of a child
# that sets nothing, the read runs (exit 0) and prints the file. The section's
# level is dropped the same way: a parent's "level": "hard" leaves a child's
# own entries advisory.
#
# History (traced): function-scope capabilities came in 4589acd3. A98 (FIXED
# 2026-11-09) put a floor under an extends child and named
# `capabilities.functions` among the areas "by this PR's scope, left for the
# owner" -- KNOWN AND OPEN, not decided. A315 (2026-12-14) swept the 39
# top-level GovernanceRules sections the merge never named, under the owner's
# decision of 2026-12-14 ("sweep all 39, fix each that loosens a parent");
# capabilities is a section the merge DOES name, so its sub-field functions was
# outside that sweep's vocabulary. No commit ever merged it. Classified: never
# built; left open by A98 and not reached by A315.
#
# What is asserted, and on what authority:
#   FX-01..04, FX-06: the parent's restriction reaches a child that does not
#     loosen it -- A315's decision applied to a sub-field. The owner has not
#     ruled on this sub-field (A98 left it open); this suite is the case for
#     ruling that A315's rule covers it.
#   FX-05, FX-10: a child's own entry cannot widen the parent's (narrow only,
#     the intersection F8 applies down the call stack) -- A98's decided rule
#     for allowlists (2026-11-06) applied to an area A98's PR left for the
#     owner. Proposed by the session that wrote this suite; adopted 2026-12-19
#     under the owner's delegation of theme decisions (2026-12-11), recorded in
#     A324. A later owner decision otherwise changes FX-05 and FX-10 with it
#     quoted.
#
# The fix: floorFunctionScopes() in applyExtendsFloor(), under both merge
# strategies.
#
#   FX-a   CONTROL  the policy flat refuses pure_fn's read (exit 3)
#   FX-b   CONTROL  the same fixture with FS_READ declared runs and prints the
#                   file -- the refusal in FX-a is the function tier's
#   FX-01  a child that sets nothing: the parent's denial holds     (RED)
#   FX-02  a child that declares another function: still holds      (RED)
#   FX-03  the parent's "default" entry reaches the child           (RED)
#   FX-04  the parent's section level (hard) applies to the child's own
#          entry -- refused, not advisory                           (RED)
#   FX-05  a child naming pure_fn WIDER than the parent: refused, at load
#          (exit 4) or at the call (exit 3), never run              (RED)
#   FX-06  the parent's denial loosened in place, child unchanged: the child's
#          reload is REFUSED naming capabilities.functions          (RED)
#   FX-06c CONTROL  the parent's own reload of that change is refused
#   FX-07  the parent's "main" entry (the top level, A186) reaches the child:
#          a top-level read is refused                            (RED)
#   FX-08  two levels: a grandparent that sets only "level": "hard" makes a
#          grandchild's own entry refuse -- through a middle file that sets
#          nothing                                                (RED)
#   FX-09  a child whose own level string is unknown (the gate disabled, as an
#          unknown level disables it in one file) keeps the parent's hard
#          level: still refused                                   (RED)
#   FX-09a the same under a parent at ADVISORY, where the stricter of the two
#          levels is not enough (advisory and a disabled gate both refuse
#          nothing): the parent's advisory report still appears     (RED)
#   FX-10  the parent's "default" denies, the child names pure_fn WIDER: the
#          child's entry is intersected with the parent's default, so the read
#          is refused -- a child cannot widen the parent through "default" (RED)
#   FX-C1  CONTROL  a parent that grants FS_READ: the child runs (no over-refusal)
#   FX-C2  CONTROL  a parent that restricts only other_fn: pure_fn runs
#   FX-C3  CONTROL  a child's own narrowing of an unrestricted parent applies
#   FX-C4  CONTROL  the parent tightened in place: the child's reload is accepted
#
# Kill table (each mutant applied alone to the fix, rebuilt, this suite run;
# observed 2026-12-19):
#   N1 the floor does not merge function scopes   FX-01..05 FX-06 FX-07 FX-08
#                                                 FX-09 FX-09a FX-10
#   N2 the child's entry wins (no intersection)   FX-05 FX-10
#   N3 the level is not floored                   FX-01..05 FX-07 FX-08 FX-09
#                                                 FX-09a FX-10
#   N4 a child's disabled level is not replaced   FX-09a
#   N5 the child is not marked as declaring it    FX-08
#   N6 no fall-back to "default" in the merge     FX-10
# Red first (observed 2026-12-19 on 5b3fc793): FX-01..10 and FX-06 fail (11);
# the seven controls pass.
#
# Usage: test_extends_function_capabilities.sh [path/to/naab-lang] (naab-gov
# beside it, or NAAB_GOV). Exit 1 on any FAIL (a control that did not hold is a FAIL); 0 otherwise, with
# UNMEASURABLE arms printed for skip_tally.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-${NAAB:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
case "$GOV" in /*) ;; *) GOV="$(cd "$(dirname "$GOV")" && pwd)/$(basename "$GOV")" ;; esac
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_xfc_XXXXXX")
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | tail -6 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done
# Captured first: under pipefail `cmd | grep -q` fails on cmd's non-zero exit.
V=$("$NAAB" --version 2>&1 || true); grep -q "^naab-lang " <<<"$V" || { echo "UNMEASURABLE: $NAAB is not naab-lang"; exit 1; }
V=$("$GOV" ratchet 2>&1 || true); grep -q "Usage: naab-gov ratchet" <<<"$V" || { echo "UNMEASURABLE: $GOV is not naab-gov"; exit 1; }

BASE='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"}'
SECRET="xfc_secret_$$"

# proj ID PARENT_FUNCTIONS CHILD_FUNCTIONS -- a project whose govern.json
# extends ./policies/base.json. PARENT_FUNCTIONS / CHILD_FUNCTIONS are the
# capabilities.functions objects as JSON, or "" for none. CHILD "flat" writes
# the parent's policy as govern.json itself.
proj() {
    local d="$W/$1"; mkdir -p "$d/policies"
    echo "$SECRET" > "$d/d.txt"
    printf 'fn pure_fn() { return file.read("d.txt") }\nfn other_fn() { return 1 }\nmain {\n    let r = pure_fn()\n    print("OUT=" + r)\n    print("DONE")\n}\n' > "$d/p.naab"
    local pf=""; [ -n "$2" ] && pf=",\"functions\":$2"
    printf '{%s,"capabilities":{"filesystem":{"mode":"read"}%s}}\n' "$BASE" "$pf" > "$d/policies/base.json"
    if [ "$3" = "flat" ]; then cp "$d/policies/base.json" "$d/govern.json"
    elif [ -n "$3" ]; then printf '{"version":"5.0","mode":"enforce","extends":"./policies/base.json","capabilities":{"functions":%s}}\n' "$3" > "$d/govern.json"
    else printf '{"version":"5.0","mode":"enforce","extends":"./policies/base.json"}\n' > "$d/govern.json"; fi
    python3 -c 'import json,sys; [json.load(open(f)) for f in sys.argv[1:]]' "$d/govern.json" "$d/policies/base.json" \
        || { RC=99; OUT="FIXTURE BROKEN"; return 1; }
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
}
ran()     { [ "$RC" -eq 0 ] && grep -q "^OUT=$SECRET" <<<"$OUT" && grep -q "^DONE" <<<"$OUT"; }
refused() { [ "$RC" -eq 3 ] && grep -q "capabilities.functions" <<<"$OUT" && ! grep -q "OUT=$SECRET" <<<"$OUT"; }

DENY='{"level":"hard","pure_fn":{"allowed_actions":[]}}'
GRANT='{"level":"hard","pure_fn":{"allowed_actions":["FS_READ"]}}'

echo "== controls: the policy used directly"
proj FXa "$DENY" flat
if refused; then pass FX-a "CONTROL: flat, pure_fn's read is refused"; live=1
else fail FX-a "flat policy did not refuse pure_fn's read (rc=$RC)" "$OUT"; live=0; fi
proj FXb "$GRANT" flat
if ran; then pass FX-b "CONTROL: flat, FS_READ declared, the read runs"
else fail FX-b "the granted fixture did not run (rc=$RC)" "$OUT"; live=0; fi

arm() {  # arm ID DESC PARENT CHILD   (expects a refusal)
    if [ "$live" -ne 1 ]; then unm "$1" "the flat controls did not hold"; return; fi
    proj "$1" "$3" "$4"
    if refused; then pass "$1" "$2"
    else fail "$1" "$2: NOT refused (rc=$RC)" "$OUT"; fi
}
echo "== X15: the parent's function tier in a child"
arm FX-01 "a child that sets nothing keeps the parent's denial" "$DENY" ""
arm FX-02 "a child declaring another function keeps the parent's denial" "$DENY" '{"other_fn":{"allowed_actions":["FS_READ"]}}'
arm FX-03 "the parent's default entry reaches the child" '{"level":"hard","default":{"allowed_actions":[]}}' ""
arm FX-04 "the parent's hard level applies to the child's own entry" '{"level":"hard"}' '{"pure_fn":{"allowed_actions":[]}}'

if [ "$live" -ne 1 ]; then unm FX-05 "the flat controls did not hold"
else
    proj FX05 "$DENY" '{"pure_fn":{"allowed_actions":["FS_READ"]}}'
    if { [ "$RC" -eq 3 ] || [ "$RC" -eq 4 ]; } && ! grep -q "OUT=$SECRET" <<<"$OUT" && grep -q "capabilities.functions" <<<"$OUT"; then
        pass FX-05 "a child widening pure_fn is refused (exit $RC)"
    else fail FX-05 "a child widened the parent's pure_fn and it ran (rc=$RC)" "$OUT"; fi
fi

if [ "$live" -ne 1 ]; then for a in FX-07 FX-08 FX-09 FX-09a FX-10; do unm "$a" "the flat controls did not hold"; done
else
    # FX-07: the read at the top level, the parent's entry for it is "main".
    d="$W/FX07"; mkdir -p "$d/policies"; echo "$SECRET" > "$d/d.txt"
    printf 'main {\n    let r = file.read("d.txt")\n    print("OUT=" + r)\n    print("DONE")\n}\n' > "$d/p.naab"
    printf '{%s,"capabilities":{"filesystem":{"mode":"read"},"functions":{"level":"hard","main":{"allowed_actions":[]}}}}\n' "$BASE" > "$d/policies/base.json"
    printf '{"version":"5.0","mode":"enforce","extends":"./policies/base.json"}\n' > "$d/govern.json"
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
    if refused; then pass FX-07 "the parent's main entry reaches the child: the top-level read is refused"
    else fail FX-07 "the parent's main entry did not reach the child (rc=$RC)" "$OUT"; fi
    # FX-08: grandparent {"level":"hard"} -> middle (nothing) -> child entry.
    d="$W/FX08"; mkdir -p "$d/policies"; echo "$SECRET" > "$d/d.txt"
    printf 'fn pure_fn() { return file.read("d.txt") }\nmain {\n    let r = pure_fn()\n    print("OUT=" + r)\n    print("DONE")\n}\n' > "$d/p.naab"
    printf '{%s,"capabilities":{"filesystem":{"mode":"read"},"functions":{"level":"hard"}}}\n' "$BASE" > "$d/policies/grand.json"
    printf '{"version":"5.0","mode":"enforce","extends":"./grand.json"}\n' > "$d/policies/mid.json"
    printf '{"version":"5.0","mode":"enforce","extends":"./policies/mid.json","capabilities":{"functions":{"pure_fn":{"allowed_actions":[]}}}}\n' > "$d/govern.json"
    RC=0; OUT=$(cd "$d" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
    if refused; then pass FX-08 "a grandparent's hard level reaches the child's own entry through a middle file"
    else fail FX-08 "a grandparent's hard level did not reach the child (rc=$RC)" "$OUT"; fi
    # FX-09: the child's own level is a string no level matches.
    proj FX09 "$DENY" '{"level":"x15-not-a-level"}'
    if refused; then pass FX-09 "a child's unknown level does not switch off the parent's hard gate"
    else fail FX-09 "a child's unknown level switched off the parent's gate (rc=$RC)" "$OUT"; fi
    # FX-09a: under an advisory parent the read runs either way; what differs is
    # whether the parent's gate still reports it.
    proj FX09a '{"level":"advisory","pure_fn":{"allowed_actions":[]}}' '{"level":"x15-not-a-level"}'
    if [ "$RC" -eq 0 ] && grep -qF "Rule: capabilities.functions.pure_fn.allowed_actions" <<<"$OUT"; then
        pass FX-09a "a child's unknown level under an advisory parent: the parent's report still appears"
    else fail FX-09a "a child's unknown level silenced the parent's advisory gate (rc=$RC)" "$OUT"; fi
    # FX-10: the parent restricts by "default" only; the child names pure_fn wider.
    proj FX10 '{"level":"hard","default":{"allowed_actions":[]}}' '{"pure_fn":{"allowed_actions":["FS_READ"]}}'
    if refused; then pass FX-10 "a child entry wider than the parent's default is intersected with it: refused"
    else fail FX-10 "a child entry widened the parent's default and the read ran (rc=$RC)" "$OUT"; fi
fi

echo "== X15 through the reload ratchet"
R="$W/rat"; mkdir -p "$R/old/policies" "$R/new/policies" "$R/tight_old/policies" "$R/tight_new/policies"
printf '{%s,"capabilities":{"filesystem":{"mode":"read"},"functions":%s}}\n' "$BASE" "$DENY"  > "$R/old/policies/base.json"
printf '{%s,"capabilities":{"filesystem":{"mode":"read"},"functions":%s}}\n' "$BASE" "$GRANT" > "$R/new/policies/base.json"
for d in old new; do printf '{"version":"5.0","mode":"enforce","extends":"./policies/base.json"}\n' > "$R/$d/govern.json"; done
ratchet() { RC=0; OUT=$(cd "$R" && timeout 60 "$GOV" ratchet "$1" "$2" --ratchet-only 2>&1) || RC=$?; }
ratchet "$R/old/policies/base.json" "$R/new/policies/base.json"
if [ "$RC" -eq 1 ] && grep -q "capabilities.functions.pure_fn" <<<"$OUT"; then pass FX-06c "CONTROL: the parent's own reload of the grant is refused"; rl=1
else fail FX-06c "the parent's own loosening was not refused (rc=$RC)" "$OUT"; rl=0; fi
if [ "$rl" -ne 1 ]; then unm FX-06 "FX-06c did not hold"
else
    ratchet "$R/old/govern.json" "$R/new/govern.json"
    if [ "$RC" -eq 1 ] && grep -q "REFUSED" <<<"$OUT" && grep -q "capabilities.functions" <<<"$OUT"; then
        pass FX-06 "the parent's grant, child unchanged: the child's reload is refused"
    else fail FX-06 "the parent's grant, child unchanged: the child's reload was not refused (rc=$RC)" "$OUT"; fi
fi
cp "$R/new/policies/base.json" "$R/tight_old/policies/base.json"
cp "$R/old/policies/base.json" "$R/tight_new/policies/base.json"
for d in tight_old tight_new; do cp "$R/old/govern.json" "$R/$d/govern.json"; done
ratchet "$R/tight_old/govern.json" "$R/tight_new/govern.json"
if [ "$RC" -eq 0 ] && grep -q "ACCEPTED" <<<"$OUT"; then pass FX-C4 "CONTROL: the parent tightened in place: the child's reload is accepted"
else fail FX-C4 "a tightened parent's child reload was refused (over-refusal) (rc=$RC)" "$OUT"; fi

echo "== controls: no over-refusal"
proj FXC1 "$GRANT" ""
if ran; then pass FX-C1 "CONTROL: a parent granting FS_READ: the child runs"
else fail FX-C1 "a parent granting FS_READ: the child did not run (rc=$RC)" "$OUT"; fi
proj FXC2 '{"level":"hard","other_fn":{"allowed_actions":[]}}' ""
if ran; then pass FX-C2 "CONTROL: a parent restricting only other_fn: pure_fn runs"
else fail FX-C2 "pure_fn was refused under a parent that names only other_fn (rc=$RC)" "$OUT"; fi
proj FXC3 "" "$DENY"
if refused; then pass FX-C3 "CONTROL: a child's own denial applies"
else fail FX-C3 "a child's own denial did not apply (rc=$RC)" "$OUT"; fi

echo ""
echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"
# An arm that could not be measured on this runner (no executor) prints
# UNMEASURABLE for tests/helpers/skip_tally.sh and does not fail the suite; a
# control that did not hold is a FAIL, never an UNMEASURABLE exit 0.
[ "$FAIL" -eq 0 ]
