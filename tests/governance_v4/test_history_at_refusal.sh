#!/usr/bin/env bash
# ============================================================
# test_history_at_refusal.sh -- the run history speaks at a refusal
# (Bundle 22 PR 1: the owner's decisions of 2026-11-29)
#
# Three things, each about what a refusal says or remembers:
#   * `naab-lang init` writes the `history` guidance source, so in a project
#     init made, a rule's refusal shows what earlier runs refused under it and
#     what later passed (the source existed, and init wrote none);
#   * A240: a NAAb function's no_incomplete_logic refusal is made by the
#     whole-source check, which named no function, so history never remembered
#     it; the refusal now names the function its line sits in;
#   * A238: a history reset after a chain key change said the telemetry file
#     no longer held the history; it now names the two causes it cannot tell
#     apart (a changed key, an edited line).
#
#   HA-00  CONTROL: a comment-only catch is refused by no_incomplete_logic
#   HA-01  that refusal's RuleViolation row names the function and the file,
#          and the run writes a HISTORY_CARRY remembering it (A240)
#   HA-01m the same inside main{} names "main"
#   HA-01n a refused line after a nested function, inside the outer one,
#          names the outer function (the innermost declaration that holds it)
#   HA-02  after the function is repaired, a later no_incomplete_logic refusal
#          of another function shows the precedent naming the repaired one;
#          HA-02c CONTROL: the same last program in a fresh project shows none
#   HA-03  a project init made shows the history guidance section at a repeat
#          refusal (init's config, unchanged); HA-03c CONTROL: the same three
#          runs with guidance switched off show no section (switched off, not
#          the key removed: since Bundle 22 PR 3 no key means default guidance)
#   HA-03s init's config lists exactly the history source
#   HA-04  a keyed chain read under another key resets with the new reason;
#          HA-04k CONTROL: under the same key the next run loads, no reset;
#          HA-04g CONTROL: an anchor whose line was replaced keeps the old
#          reason ("no longer holds")
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   M-H1  checkNaabSourceText does not pass the whole source  -> HA-01 HA-01m HA-01n HA-02 red
#   M-H2  enclosingDeclaration returns the first declaration above
#         (no span check)                                     -> HA-01n red (names the inner fn)
#   M-H3  init writes no guidance source                      -> HA-03s HA-03 red
#   M-H4  the verification case keeps kResetCarryGone         -> HA-04 red
#   M-H5  every anchor failure reads as the verification case -> HA-04g red
# On master (62ed81e8) HA-01, HA-01m, HA-01n, HA-02, HA-03, HA-03s and HA-04 are red;
# the controls pass there.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_histref_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { local d="${3:-}"; d="${d//$'\r'/\\r}"; FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${d:+ -- $d}"; }

echo "=== test_history_at_refusal.sh ==="
[ -x "$NAAB" ] || { echo "  UNMEASURABLE: naab-lang not built"; exit 1; }

# cfg DIR [TEL_EXTRA]: incomplete logic hard, telemetry chained.
cfg() {
    mkdir -p "$1"
    printf '{"mode": "enforce", "security": {"sandbox_level": "elevated"},\n "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true%s}},\n "code_quality": {"no_incomplete_logic": {"enabled": true, "level": "hard"}}}\n' "${2:-}" > "$1/govern.json"
}
# cfg_os DIR [TEL_EXTRA]: oversimplification hard instead -- a refusal every
# build remembers, so the A238 arms do not rest on A240's fix.
cfg_os() {
    mkdir -p "$1"
    printf '{"mode": "enforce", "security": {"sandbox_level": "elevated"},\n "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true%s}},\n "code_quality": {"no_oversimplification": {"enabled": true, "level": "hard"}}}\n' "${2:-}" > "$1/govern.json"
}
runp() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" run t.naab 2>&1) || RC=$?; }
rule_of() { grep -m1 -oE 'Rule: [a-z_.]+' <<<"$OUT" | cut -d' ' -f2; }
# rows FILE EXPR: EXPR sees `ev` (telemetry events in file order); prints bytes.
# The file reaches python as bytes on stdin, never as a path: a native Windows
# python cannot open an MSYS path (CLAUDE.md, the output-channel gotcha).
ROWS_PY='
import json, sys
ev = []
for line in sys.stdin.buffer:
    try:
        ev.append(json.loads(line))
    except ValueError:
        pass
def out(s):
    sys.stdout.buffer.write((str(s) + "\n").encode("utf-8"))
exec(sys.argv[1])
'
rows() { python3 -I -c "$ROWS_PY" "$2" < "$1"; }

# Two functions, each swallowing an error in a comment-only catch. The
# whole-source check refuses on the first one it reaches.
BAD_FIRST=$'fn load(p) {\n    try {\n        return p + 1\n    } catch (e) {\n        // ignore\n    }\n    return 0\n}\nmain {\n    print(load(1))\n}\n'
GOOD_FIRST=$'fn load(p) {\n    try {\n        return p + 1\n    } catch (e) {\n        print("load failed: " + string(e))\n        throw e\n    }\n}\nmain {\n    print(load(1))\n}\n'
BAD_SECOND=$'fn load(p) {\n    try {\n        return p + 1\n    } catch (e) {\n        print("load failed: " + string(e))\n        throw e\n    }\n}\nfn save(p) {\n    try {\n        return p\n    } catch (e) {\n        // ignore\n    }\n    return 0\n}\nmain {\n    print(load(1))\n    print(save(2))\n}\n'
BAD_MAIN=$'main {\n    try {\n        print(1)\n    } catch (e) {\n        // ignore\n    }\n}\n'

# ---- HA-00 / HA-01 ------------------------------------------------------------------
A="$TEST_TMP/a"; cfg "$A"; printf '%s' "$BAD_FIRST" > "$A/t.naab"; runp "$A"
if [ "$RC" = 3 ] && [ "$(rule_of)" = code_quality.no_incomplete_logic ]; then
    pass HA-00 "CONTROL: a comment-only catch is refused by no_incomplete_logic"
else
    fail HA-00 "the fixture does not trip the check; nothing below can be read" "rc=$RC rule=$(rule_of)"
    echo "Result: $PASS passed, $FAIL failed"; exit 1
fi
S1=$(rows "$A/tele.jsonl" '
v=[e for e in ev if e.get("event_type")=="RuleViolation" and e.get("rule_name")=="code_quality.no_incomplete_logic" and e.get("result")=="block"]
c=[e for e in ev if e.get("event_type")=="HISTORY_CARRY"]
ent=[x for e in c for x in (e.get("entries") or []) if x.get("rule")=="code_quality.no_incomplete_logic"]
out("%s|%s|%s|%s" % (v[0].get("subject_function","") if v else "", v[0].get("subject_file","") if v else "", "fp" if v and v[0].get("subject_fp") else "", ent[0].get("function","") if ent else ""))')
if [ "$S1" = "load|t.naab|fp|load" ]; then
    pass HA-01 "the refusal names the function and file, and the run remembers it"
else
    fail HA-01 "the whole-source refusal has no subject, or the wrong one" "got=$S1"
fi
M="$TEST_TMP/m"; cfg "$M"; printf '%s' "$BAD_MAIN" > "$M/t.naab"; runp "$M"
SM=$(rows "$M/tele.jsonl" '
v=[e for e in ev if e.get("event_type")=="RuleViolation" and e.get("rule_name")=="code_quality.no_incomplete_logic" and e.get("result")=="block"]
out(v[0].get("subject_function","") if v else "-")')
if [ "$RC" = 3 ] && [ "$SM" = main ]; then
    pass HA-01m "a refusal inside main{} names \"main\""
else
    fail HA-01m "a main-block refusal names no subject" "rc=$RC got=$SM"
fi

BAD_NESTED=$'fn outer(p) {\n    fn inner(q) {\n        return q + 1\n    }\n    try {\n        return inner(p)\n    } catch (e) {\n        // ignore\n    }\n    return 0\n}\nmain {\n    print(outer(1))\n}\n'
NST="$TEST_TMP/n"; cfg "$NST"; printf '%s' "$BAD_NESTED" > "$NST/t.naab"; runp "$NST"
SN=$(rows "$NST/tele.jsonl" '
v=[e for e in ev if e.get("event_type")=="RuleViolation" and e.get("rule_name")=="code_quality.no_incomplete_logic" and e.get("result")=="block"]
out(v[0].get("subject_function","") if v else "-")')
if [ "$RC" = 3 ] && [ "$SN" = outer ]; then
    pass HA-01n "a refused line after a nested function names the outer one"
else
    fail HA-01n "the refusal names the wrong declaration" "rc=$RC got=$SN"
fi

# ---- HA-02 / HA-02c: precedent ------------------------------------------------------
printf '%s' "$GOOD_FIRST" > "$A/t.naab"; runp "$A"; A2=$RC
printf '%s' "$BAD_SECOND" > "$A/t.naab"; runp "$A"; A3=$RC; A3OUT="$OUT"
if [ "$A2" = 0 ] && [ "$A3" = 3 ] && grep -q 'Precedent for code_quality.no_incomplete_logic: fn load (t.naab)' <<<"$A3OUT"; then
    pass HA-02 "after the repair, a later refusal shows the precedent naming the repaired function"
else
    fail HA-02 "no precedent for an incomplete-logic repair" "repair=$A2 last=$A3"
fi
F="$TEST_TMP/fresh"; cfg "$F"; printf '%s' "$BAD_SECOND" > "$F/t.naab"; runp "$F"
if [ "$RC" = 3 ] && ! grep -q 'Precedent for' <<<"$OUT"; then
    pass HA-02c "CONTROL: the same last program in a fresh project shows no precedent"
else
    fail HA-02c "a precedent with no history" "rc=$RC"
fi

# ---- HA-03 / HA-03c / HA-03s: init's history guidance source ---------------------------
I="$TEST_TMP/init"; mkdir -p "$I"
(cd "$I" && echo "" | "$NAAB" init --governance --governance-preset standard --force >/dev/null 2>&1)
SRC=$(python3 -I -c 'import json,sys; d=json.load(sys.stdin.buffer); sys.stdout.buffer.write(json.dumps(d.get("guidance",{}).get("sources")).encode("ascii"))' < "$I/govern.json" 2>/dev/null)
if [ "$SRC" = '[{"type": "history"}]' ]; then
    pass HA-03s "init's config lists the history guidance source, and only it"
else
    fail HA-03s "init writes no history guidance source" "sources=$SRC"
fi
OS_FIRST=$'fn evens(xs) {\n    return []\n}\nmain {\n    print(evens([1, 2]))\n}\n'
OS_FIXED=$'fn evens(xs) {\n    let out = []\n    for x in xs {\n        if x % 2 == 0 { out = out + [x] }\n    }\n    return out\n}\nmain {\n    print(evens([1, 2]))\n}\n'
OS_OTHER=$'fn evens(xs) {\n    let out = []\n    for x in xs {\n        if x % 2 == 0 { out = out + [x] }\n    }\n    return out\n}\nfn odds(xs) {\n    return []\n}\nmain {\n    print(evens([1, 2]))\n    print(odds([1, 2]))\n}\n'
three_runs() {  # DIR: refused, repaired, refused again. Sets R1 R2 R3 and OUT3.
    printf '%s' "$OS_FIRST" > "$1/t.naab"; runp "$1"; R1=$RC
    printf '%s' "$OS_FIXED" > "$1/t.naab"; runp "$1"; R2=$RC
    printf '%s' "$OS_OTHER" > "$1/t.naab"; runp "$1"; R3=$RC; OUT3="$OUT"
}
three_runs "$I"
if [ "$R1" = 3 ] && [ "$R2" = 0 ] && [ "$R3" = 3 ] && grep -q 'Project guidance (history > code_quality.no_oversimplification)' <<<"$OUT3"; then
    pass HA-03 "in an init project a repeat refusal shows the history guidance section"
else
    fail HA-03 "no history guidance at the repeat refusal" "runs=$R1/$R2/$R3"
fi
IC="$TEST_TMP/init_nosrc"; mkdir -p "$IC"
# Guidance switched off, not the key removed: since Bundle 22 PR 3 (the owner's
# decision of 2026-12-10) a govern.json with NO guidance key gets default
# guidance, the history source included, so removing the key no longer means
# "without the source".
python3 -I -c 'import json,sys; d=json.load(sys.stdin.buffer); d["guidance"]={"enabled": False}; sys.stdout.buffer.write(json.dumps(d).encode("utf-8"))' < "$I/govern.json" > "$IC/govern.json"
three_runs "$IC"
if [ "$R1" = 3 ] && [ "$R2" = 0 ] && [ "$R3" = 3 ] && ! grep -q 'Project guidance' <<<"$OUT3"; then
    pass HA-03c "CONTROL: without the source the same three runs show no guidance section"
else
    fail HA-03c "a guidance section with no source, or the runs differ" "runs=$R1/$R2/$R3"
fi

# ---- HA-04 / HA-04k / HA-04g: the reset reason ----------------------------------------
K="$TEST_TMP/k"; cfg_os "$K" ', "hmac_key_env": "NAAB_HA_CHAIN_KEY"'
printf '%s' "$OS_FIRST" > "$K/t.naab"
krun() { RC=0; OUT=$(cd "$K" && NAAB_HA_CHAIN_KEY="$1" timeout 120s "$NAAB" run t.naab 2>&1) || RC=$?; }
krun key-one-ha; K1=$RC
krun key-one-ha; K2OUT="$OUT"
if [ "$K1" = 3 ] && ! grep -q 'History: reset' <<<"$K2OUT" && grep -qE 'History: [1-9][0-9]* refusal' <<<"$K2OUT"; then
    pass HA-04k "CONTROL: under the same key the next run loads its history"
else
    fail HA-04k "the keyed history does not load under its own key" "first=$K1"
fi
krun key-two-ha
if grep -q "History: reset -- the history's anchor line does not verify: the chain key changed, or the line was edited" <<<"$OUT"; then
    pass HA-04 "read under another key, history resets naming a key change or an edit"
else
    fail HA-04 "the reset after a key change gives another reason" "$(grep -m1 'History: reset' <<<"$OUT")"
fi
G="$TEST_TMP/g"; cfg_os "$G"; printf '%s' "$OS_FIRST" > "$G/t.naab"; runp "$G"
# Replace the anchored line, and everything after it, with an unrelated one.
OFF=$(python3 -I -c 'import json,sys; sys.stdout.buffer.write(str(int(json.load(sys.stdin.buffer)["offset"])).encode("ascii"))' < "$G/.naab_cache/history.anchor.json" 2>/dev/null)
if [ -n "$OFF" ]; then
    head -c "$OFF" "$G/tele.jsonl" > "$G/tele.cut"
    printf '{"event_type":"Unrelated","hash":"00"}\n%s\n' "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" >> "$G/tele.cut"
    mv "$G/tele.cut" "$G/tele.jsonl"
fi
runp "$G"
if grep -q 'History: reset -- the telemetry file no longer holds the history it was anchored to' <<<"$OUT"; then
    pass HA-04g "CONTROL: an anchor whose line was replaced keeps the 'no longer holds' reason"
else
    fail HA-04g "the replaced-line case reads as something else" "offset=${OFF:-none} $(grep -m1 'History: reset' <<<"$OUT")"
fi

echo ""
echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
