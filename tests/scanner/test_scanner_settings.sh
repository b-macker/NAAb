#!/usr/bin/env bash
# test_scanner_settings.sh -- the scanner's govern.json settings reach its
# findings (setting liveness, A167; A322).
#
# Setting liveness found no test that notices any of the scanner's 310
# settings removed. Most of them cannot be noticed by design: every check is
# on, at "soft", when the config does not name it (ScannerEngine::isEnabled /
# getLevel), so removing `"enabled": true` or `"level": "soft"` changes
# nothing. What a removal CAN change is a setting stricter than that default:
# a level of "hard" (only hard findings fail `naab-lang --scan`), a threshold,
# and `"enabled": false`. One reader (loadCheckConfigs) and one accessor per
# kind serve every check, so this suite pins the mechanism on representative
# checks, plus the nine findings that ignored it.
#
#   SS-00  STRUCTURAL: no scanner finding passes a literal level ("hard",
#          "soft", "advisory") to addIssue -- a literal ignores the configured
#          level. SS-00c: the probe flags a planted literal.
#   SS-01  a check at "hard" fails `--scan`; SS-01c CONTROL: at "soft" it
#          passes, so the level is what decides.
#   SS-02  "enabled": false removes the check's findings; SS-02c CONTROL: on,
#          the same file has them.
#   SS-03  a threshold reaches its check: long_lines.max_length 40 flags a
#          41-character line; SS-03c CONTROL: the default (120) does not.
#   SS-04  each of the eight rules that hard-coded "advisory" (nine sites)
#          reports a configured "hard" as hard (A322); SS-04c CONTROL: with no
#          level configured each is still found, as advisory -- the default
#          is unchanged.
#   SS-05  A322: a VM run prints a hard scanner finding in its pre-flight
#          notes, marked hard, and still runs (exit 0 -- the scanner refuses
#          nothing in a run); SS-05c CONTROL: an advisory finding is printed
#          too, and a line under the maximum is not. (A scanner section
#          switches every check it does not name on at soft, so other notes
#          can print in every arm.)
#
# KILL TABLE (mutants run by hand, 2026-12-17, observed; batches combined
# only mutants whose arms do not overlap, and M3 was re-run alone):
#   M1 one site's levelOr(...) put back to "advisory"   -> SS-00, SS-04
#   M2 levelOr() returns the fallback always            -> SS-04
#   M3 the pre-flight prints advisory findings only     -> SS-05
#   M4 loadCheckConfigs ignores "level"                 -> SS-01, SS-04, SS-05, SS-05c
#   M5 loadCheckConfigs ignores numeric options         -> SS-01c, SS-01, SS-03, SS-05c
#   M6 isEnabled() ignores "enabled"                    -> SS-02
#   And the setting removed as the config loads, on a test build of this
#   change (NAAB=<build>/naab-lang NAAB_DROP_SETTING=<setting>), observed
#   2026-12-18; with no removal the suite passes there (12 of 12):
#   scanner.style.long_lines.level ..................... SS-01, SS-05, SS-05c
#   scanner.style.long_lines.max_length ................ SS-01c, SS-01, SS-03, SS-05, SS-05c
#   scanner.style.debug_leftovers.enabled .............. SS-02
#   scanner.lang_rules.naab.unsafe_args_access.level ... SS-04
#
# OUTPUT CHANNEL (2026-12-18). The first version print()ed each helper's
# answer: on Windows print() ends a line with CRLF, command substitution keeps
# the CR, and "hard\r" never equals "hard". A python3 stand-in first on PATH
# that runs the real one after sys.stdout.reconfigure(newline="\r\n") turned 7
# of 12 arms red on Linux; with every answer written as bytes, 12 of 12 pass
# under it.

set -uo pipefail
PASS=0; FAIL=0; SKIP=0
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$REPO/tests/helpers/trust_setup.sh"; isolate_trust_store
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_scanset.XXXXXX")"
trap 'rm -rf "$W"' EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }

pass(){ PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail(){ FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }

BASE='"version":"4.0","mode":"enforce","security":{"sandbox_level":"elevated"}'

# scan DIR SCANNER_JSON FILE_TEXT -> RC; the JSON report is DIR/quality-report.json
scan() {
    mkdir -p "$1"; rm -f "$1/quality-report.json"
    printf '{%s,"scanner":%s}\n' "$BASE" "$2" > "$1/govern.json"
    printf '%s\n' "$3" > "$1/p.naab"
    OUT="$(cd "$1" && timeout 60 "$NAAB" --scan p.naab naab 2>&1)"; RC=$?
}
# levels DIR RULE -> the levels the report gives RULE, sorted, comma-joined.
# Every answer a python helper hands back is written as bytes with no line
# end: print() ends a line with CRLF on Windows and command substitution keeps
# the CR, so "hard\r" never equalled "hard" (reproduced on Linux with a
# python3 stand-in that sets newline="\r\n": 7 of 12 arms failed).
levels() {
    python3 -I -c '
import json, sys
try:
    d = json.load(open(sys.argv[1], "rb"))
    out = ",".join(sorted({i.get("level","") for i in d.get("issues", []) if i.get("rule") == sys.argv[2]}))
except Exception:
    out = "NO_REPORT"
sys.stdout.buffer.write(out.encode("ascii", "replace"))' "$1/quality-report.json" "$2"
}

echo "=== the scanner's settings reach its findings ==="

# --- SS-00: no literal level -------------------------------------------------
literal_sites() {  # DIR -> lines that pass a literal level as addIssue's last argument
    python3 -I - "$1" <<'PY'
import re, sys, glob, os
for f in sorted(glob.glob(os.path.join(sys.argv[1], "checks_*.cpp"))):
    s = open(f, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r'addIssue\((.*?)\);', s, re.S):
        if re.search(r',\s*"(hard|soft|advisory)"\s*$', m.group(1).strip()):
            sys.stdout.buffer.write(("%s:%d\n" % (os.path.basename(f), s[:m.start()].count("\n") + 1)).encode("ascii", "replace"))
PY
}
mkdir -p "$W/plant"; cp "$REPO"/src/scanner/checks_*.cpp "$W/plant/"
printf '\nvoid planted(std::vector<Issue>& issues) {\n    addIssue(issues, "f", 1, "planted_rule", CAT, "m", "p", "fix", "advisory");\n}\n' >> "$W/plant/checks_style.cpp"
planted="$(literal_sites "$W/plant")"
real="$(literal_sites "$REPO/src/scanner")"
if grep -q 'checks_style.cpp' <<<"$planted"; then
    pass SS-00c "CONTROL: the probe flags a planted literal level"
    if [ -z "$real" ]; then pass SS-00 "no scanner finding passes a literal level (each reads the configured one)"
    else fail SS-00 "a scanner finding ignores the configured level" "$(tr '\n' ' ' <<<"$real")"; fi
else
    fail SS-00c "CONTROL: the probe did not flag a planted literal level -- SS-00 cannot judge"
fi

LONG='main {
    print("a line that is longer than forty characters, by some way")
}'

# --- SS-01: hard fails --scan, soft does not ---------------------------------
scan "$W/s01c" '{"style":{"long_lines":{"enabled":true,"level":"soft","max_length":40}}}' "$LONG"
c_rc=$RC; c_lv="$(levels "$W/s01c" long_lines)"
scan "$W/s01" '{"style":{"long_lines":{"enabled":true,"level":"hard","max_length":40}}}' "$LONG"
s_rc=$RC; s_lv="$(levels "$W/s01" long_lines)"
if [ "$c_rc" = 0 ] && [ "$c_lv" = soft ]; then pass SS-01c "CONTROL: at soft the finding is reported and --scan passes"
else fail SS-01c "CONTROL: soft should report and pass" "rc=$c_rc levels=$c_lv"; fi
if [ "$s_rc" != 0 ] && [ "$s_lv" = hard ] && grep -q 'RESULT: FAIL' <<<"$OUT"; then
    pass SS-01 "at hard the same finding fails --scan (rc=$s_rc)"
else fail SS-01 "a hard finding should fail --scan" "rc=$s_rc levels=$s_lv"; fi

# --- SS-02: enabled false removes the check ----------------------------------
DEBUG='fn helper(x) {
    print(x)
    return x
}

main {
    helper(1)
}'
scan "$W/s02c" '{"style":{"debug_leftovers":{"enabled":true,"level":"soft"}}}' "$DEBUG"
c_lv="$(levels "$W/s02c" debug_leftovers)"
scan "$W/s02" '{"style":{"debug_leftovers":{"enabled":false,"level":"soft"}}}' "$DEBUG"
s_lv="$(levels "$W/s02" debug_leftovers)"
if [ -n "$c_lv" ] && [ "$c_lv" != NO_REPORT ]; then
    pass SS-02c "CONTROL: with the check on, the file has a debug_leftovers finding ($c_lv)"
    if [ -z "$s_lv" ]; then pass SS-02 "\"enabled\": false removes the check's findings"
    else fail SS-02 "the check still reports when disabled" "levels=$s_lv"; fi
else
    fail SS-02c "CONTROL: the fixture does not trip debug_leftovers -- SS-02 cannot judge" "levels=$c_lv: $(head -c 200 <<<"$OUT")"
fi

# --- SS-03: a threshold reaches its check ------------------------------------
LINE41='main {
    print("abcdefghijklmnopqrstuvwxyz0123")
}'
scan "$W/s03c" '{"style":{"long_lines":{"enabled":true,"level":"soft"}}}' "$LINE41"
c_lv="$(levels "$W/s03c" long_lines)"
scan "$W/s03" '{"style":{"long_lines":{"enabled":true,"level":"soft","max_length":40}}}' "$LINE41"
s_lv="$(levels "$W/s03" long_lines)"
if [ -z "$c_lv" ]; then pass SS-03c "CONTROL: at the default maximum the line is not flagged"
else fail SS-03c "CONTROL: the default maximum should not flag a 41-character line" "levels=$c_lv"; fi
if [ "$s_lv" = soft ]; then pass SS-03 "max_length 40 flags the same line"
else fail SS-03 "the configured maximum did not reach long_lines" "levels=$s_lv"; fi

# --- SS-04: the nine sites that hard-coded "advisory" ------------------------
FIX='use json

fn walk(n) {
    return walk(n - 1)
}

fn compute(x) {
    let unused_value = x * 2
    return {"total": 0, "result": x}
}

main {
    let first = args[0]
    let h = agent.create("reviewer")
    let data = file.read("notes.txt")
    let r = agent.send(h, data)
    let enc = <<python -> JSON
import json
json.dumps({"a": 1})
>>
    print(compute(walk))
}'
RULES="code_quality:recursive_no_base_case code_quality:assigned_never_read naab:unsafe_args_access naab:json_double_encode naab:hardcoded_return_value naab:agent_unchecked_send naab:agent_prompt_from_file redundancy:unused_imports"
hard_cfg="$(python3 -I -c '
import json, sys
o = {}
for spec in sys.argv[1].split():
    cat, rule = spec.split(":")
    if cat == "naab": o.setdefault("lang_rules", {}).setdefault("naab", {})[rule] = {"enabled": True, "level": "hard"}
    else: o.setdefault(cat, {})[rule] = {"enabled": True, "level": "hard"}
sys.stdout.buffer.write(json.dumps(o).encode("ascii"))' "$RULES")"
scan "$W/s04c" '{}' "$FIX"
scan "$W/s04" "$hard_cfg" "$FIX"
bad_c=""; bad_s=""
for spec in $RULES; do
    r="${spec#*:}"
    [ "$(levels "$W/s04c" "$r")" = advisory ] || bad_c="$bad_c $r=$(levels "$W/s04c" "$r")"
    [ "$(levels "$W/s04" "$r")" = hard ] || bad_s="$bad_s $r=$(levels "$W/s04" "$r")"
done
if [ -z "$bad_c" ]; then pass SS-04c "CONTROL: with no level configured, all eight rules are found, as advisory"
else fail SS-04c "CONTROL: each of the eight rules should be found as advisory" "$bad_c"; fi
if [ -z "$bad_s" ]; then pass SS-04 "each of the eight rules reports a configured \"hard\" as hard"
else fail SS-04 "a configured level was ignored" "$bad_s"; fi

# --- SS-05: a VM run shows a hard scanner finding (A322) ---------------------
run_vm() {  # DIR SCANNER_JSON PROGRAM -> OUT RC
    mkdir -p "$1"
    printf '{%s,"scanner":%s}\n' "$BASE" "$2" > "$1/govern.json"
    printf '%s\n' "$3" > "$1/p.naab"
    OUT="$(cd "$1" && timeout 60 "$NAAB" run p.naab 2>&1)"; RC=$?
}
run_vm "$W/s05" '{"style":{"long_lines":{"enabled":true,"level":"hard","max_length":40}}}' "$LONG"
if [ "$RC" = 0 ] && grep -q 'Pre-flight notes (1 hard' <<<"$OUT" && grep -q '\[hard\] Line 2: style.long_lines' <<<"$OUT" \
   && grep -q 'a line that is longer' <<<"$OUT"; then
    pass SS-05 "a VM run prints the hard scanner finding and still runs (exit 0)"
else fail SS-05 "the hard scanner finding is not shown, or the run did not complete" "rc=$RC: $(grep -i 'scanner\|pre-flight' <<<"$OUT" | head -3 | tr '\n' ' ')"; fi
run_vm "$W/s05c" '{"style":{"long_lines":{"enabled":true,"level":"advisory","max_length":40}}}' "$LONG"
adv_ok=0; grep -q '\[advisory\] Line 2: style.long_lines' <<<"$OUT" && [ "$RC" = 0 ] && adv_ok=1
run_vm "$W/s05n" '{"style":{"long_lines":{"enabled":true,"level":"hard","max_length":400}}}' "$LONG"
if [ "$adv_ok" = 1 ] && [ "$RC" = 0 ] && ! grep -q 'style.long_lines' <<<"$OUT" && ! grep -q '\[hard\]' <<<"$OUT"; then
    pass SS-05c "CONTROL: an advisory finding is printed too, and a line under the maximum is not"
else fail SS-05c "CONTROL: advisory shown / nothing for a short line" "adv_ok=$adv_ok rc=$RC: $(grep 'Pre-flight\|long_lines' <<<"$OUT" | head -2 | tr '\n' ' ')"; fi

echo ""
echo "  Passed: $PASS   Failed: $FAIL"
[ "$FAIL" -gt 0 ] && exit 1
exit 0
