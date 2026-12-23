#!/usr/bin/env bash
# ============================================================
# test_no_effect_settings.sh -- a setting that enforces nothing says so
#
# Settings-liveness step 3 (docs/settings-liveness.md, A175). The owner's
# decision of 2026-11-16: of the template settings that look like protection
# and stop nothing, the ones with no clear meaning, no detector, or a working
# setting that does the job leave the template and naab-lang init, and the
# loader warns when a config sets one (warnNoEffectSettings() in
# governance_config.cpp). The settings that guard nothing at all (formatting,
# loader options, sub-options) leave quietly. Both groups are listed in
# tests/governance_v4/template_coverage_baseline.txt; this suite reads the
# WARNED group from there, so the loader's table and the record are compared,
# not copied.
#
#   NE-00   CONTROL: a config with none of them, and one with a working sibling
#           in the same sections, prints no such warning
#   NE-01   each WARNED setting, set alone, is named by exactly one warning
#   NE-02   all of them at once: the warned names are exactly the WARNED group
#   NE-03   the shipped template runs Hello World with no such warning
#   NE-04   no init preset writes a setting from either step-3 group
#   NE-05*  the warning tells the truth: the setting at a value that must trip
#           changes nothing, while a working setting with the same meaning
#           refuses the same program in the same harness. a-f run in-process
#           (JavaScript, the code-injection check, the audit trail) on every
#           platform, so a control that does not fire there is a FAILURE: the
#           harness cannot judge the setting. Only g, a child process under
#           rlimits, may read UNMEASURABLE.
#     a  limits.execution.total_executions   vs limits.execution.polyglot_blocks
#     b  code_injection.block_ldap/xpath/template_injection
#                                            vs block_sql_injection_patterns
#     c  polyglot.parallel.timeout_per_block vs limits.timeout.per_block
#     d  polyglot.output.max_output_lines, restrictions.polyglot_output.max_size
#                                            vs limits.data.output_size
#     e  polyglot.output.require_json_pipe, polyglot_output.require_structured /
#        validate_json                       vs restrictions.polyglot_output: "json"
#     f  audit.log_events.checks_passed/checks_failed: the trail holds no check
#        entry, while polyglot_executed writes one in the same run
#     g  limits.memory.per_block_mb          vs runtime.memory_limit (a child
#        process allocating 300 MB; UNMEASURABLE where rlimits do not bind, or
#        where the control is refused without the child's own MemoryError)
#   NE-06   A175(b): each never-parsed WARNED key of template_retired_keys.txt,
#           at a value that asks for its effect, is named by exactly one "is
#           not read" warning, and draws no unknown-key line
#   NE-07   CONTROL: the same keys at a value that asks for nothing (false, 0,
#           []) draw none -- an old init config is told only what it asked for
#   NE-08   all of them at once: the names are exactly the record's group
#   NE-09   the never-parsed MOVED OUT keys, all set, draw no line at all (they
#           stay known to the nested unknown-key validator); NE-09c is the
#           control that this probe sees an unknown key beside them
#   NE-10   no init preset (every language, taint on) writes a never-parsed key
#   NE-11*  the hint names a setting that works: a imports.blocked_from vs
#           imports.blocked; b custom_rules[].multiline vs (?:^|\n)
#   NE-12*  A342: polyglot_optimization.verification (and its drift_tracking)
#           compares results on the tree-walker only, and says so at load.
#           a each `enabled: true` is named by one warning; b absent or false,
#           and the shipped template, draw none; c the warning is true: the same
#           program under audit is compared with --tree-walk and not without it
#   Traced only, no arm: input_size (no defined meaning), max_parallel_blocks,
#   the persistent_runtime limits, max_bound_variables, require_naab_return,
#   validate_encoding, record_decisions, record_proof_objects -- each has no
#   reader outside the loader, the extends merge and the ratchet.
#
# KILL TABLE (each mutant run by hand on 2026-11-16; each turned its arm red)
#   K1 the warnNoEffectSettings() call removed           -> NE-01, NE-02
#   K2 the input_size entry removed from the table        -> NE-01[input_size], NE-02
#   K3 warn whether or not the setting is present         -> NE-00
#   K4 init writes limits.execution.total_executions again -> NE-04
#   K5 the template lists audit.log_events.checks_failed  -> NE-03
#   K6 total_executions loaded as polyglot_blocks, inside its if -> NE-05a
#      (first written outside the brace-less if, it also broke the control
#      config; NE-05a then read UNMEASURABLE and the suite passed. A silent
#      in-process control now fails the arm.)
#   K7 the baseline's WARNED group gains a setting the loader does not warn
#      about (harness mutant)                             -> NE-01, NE-02
#   K8 the g control refused for another reason (shell disabled, so
#      process.run itself is refused; harness mutant)     -> NE-05g UNMEASURABLE
#      (before the MemoryError check it PASSED: a refusal of any kind counted)
# Added for A175(b) (Bundle 19 PR 4; each run by hand, each turned its arm red):
#   K9  never-parsed entries printed with the parsed wording -> NE-06, NE-08
#   K10 the ask ignored (every entry warns on presence)      -> NE-07
#   K11 "*" matched literally                                 -> NE-06[per_language], NE-08
#   K12 "[]" not walked                                       -> NE-06[custom_rules], NE-08
#   K13 config_known_keys.py without the retired groups      -> NE-09 (and
#       test_nested_unknown_keys.sh: the .inc is stale)
#   K14 init writes capabilities.time again                   -> NE-10
#   K15 restrictions.crypto.block_hardcoded_ivs dropped from the table -> NE-06, NE-08
#   K16 governance_baseline.level dropped from the table (A341) -> NE-06, NE-08
#   K16 UNKNOWN_RE matching the top-level wording only (harness mutant; it was
#       the first version of this suite) -> NE-09c
#   K17 (A321, 2026-12-17) the capabilities.shell.allow_pipes entry dropped
#       from the table -> NE-01, NE-02 (observed)
# Added for A342 (2026-12-23, each observed):
#   K18 the warnTreeWalkOnlySettings() call removed          -> NE-12a
#   K19 it warns whatever the value (kAskPresent)            -> NE-12b
#   K20 the "drift_tracking." row dropped                    -> NE-12a
#
# OUTPUT CHANNEL. build-windows at fbe08de5 failed NE-01/NE-02 with the engine
# right: the group lists were print()ed, Windows ends each line with CRLF, and
# every key reached the config with a CR on it. Reproduced on Linux with a
# python3 stand-in first on PATH that runs the real one after
# sys.stdout.reconfigure(newline="\r\n") (the old suite: the same two FAILs;
# this one: 12 passed). The lists are now written as bytes, and a CR in either
# list stops the suite before any arm (checked with a stand-in that also puts
# a CR on raw bytes: exit 1 with that message).
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="$REPO/build/naab-lang"
BASELINE="$SCRIPT_DIR/template_coverage_baseline.txt"
TEST_TMP="$(mktemp -d "${TMPDIR:-/tmp}/naab_noeffect_XXXXXX")"
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust          # unsigned configs; exit 3 must mean the gate
cleanup() { teardown_isolated_trust; [ -n "${NE_KEEP:-}" ] || rm -rf "$TEST_TMP"; }
trap cleanup EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }

WARN_RE='is parsed but not enforced -- no check reads it'

# The two step-3 groups, read from the baseline by their headings.
# Written as bytes: print() ends a line with CRLF on Windows, command
# substitution keeps the CR, and every key then carried it -- the config set
# "api.tls_cert\r", which the loader does not know, so NE-01/NE-02 saw no
# warning on build-windows (fbe08de5) while the engine was right.
group() {  # HEADING-PREFIX -> the keys listed under it
    python3 -I - "$BASELINE" "$1" <<'PY'
import sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
on = False
out = []
for l in lines:
    if l.startswith("# --- "):
        on = l.startswith(sys.argv[2])
        continue
    if on and l.strip() and not l.startswith("#"):
        out.append(l.strip())
sys.stdout.buffer.write(("\n".join(out) + "\n").encode("ascii"))
PY
}
WARNED="$(group '# --- WARNED, settings-liveness step 3')"
MOVED="$(group '# --- MOVED OUT, settings-liveness step 3')"
NW=$(grep -c . <<<"$WARNED"); NM=$(grep -c . <<<"$MOVED")
if [ "$NW" -lt 20 ] || [ "$NM" -lt 40 ]; then
    echo "  the baseline's step-3 groups were not found (warned=$NW moved=$NM)"; exit 1
fi
case "$WARNED$MOVED" in
    *$'\r'*) echo "  a step-3 group key carries a carriage return; every arm reading it would test a key the loader does not know"; exit 1 ;;
esac

# json_with KEY VALUE -> a JSON object with that dotted key set
json_with() { python3 -I -c '
import json, sys
o = {}; cur = o; parts = sys.argv[1].split(".")
for p in parts[:-1]: cur = cur.setdefault(p, {})
cur[parts[-1]] = json.loads(sys.argv[2])
print(json.dumps(o))' "$1" "$2"; }

# mk DIR EXTRA_JSON -- an ordinary enforce config with EXTRA merged in
mk() {
    mkdir -p "$1"
    python3 -I -c '
import json, sys
base = {"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}}
def merge(a, b):
    for k, v in b.items():
        if isinstance(v, dict) and isinstance(a.get(k), dict): merge(a[k], v)
        else: a[k] = v
merge(base, json.loads(sys.argv[1] or "{}"))
print(json.dumps(base, indent=1))' "${2:-}" > "$1/govern.json"
}
run() {  # DIR PROGRAM -> OUT, RC
    printf '%s\n' "$2" > "$1/p.naab"
    OUT="$(cd "$1" && "$NAAB" run p.naab 2>&1)"; RC=$?
}
HELLO='main { print("HELLO_OK") }'
warned_names() { grep -o "\"[a-z_.]*\" $WARN_RE" <<<"$OUT" | sed 's/^"\([^"]*\)".*/\1/' | sort -u; }

echo "=== a setting that enforces nothing says so (settings-liveness step 3) ==="

# --- NE-00: no warning without them ---------------------------------------
d="$TEST_TMP/ne00"; mk "$d" '{"limits": {"execution": {"polyglot_blocks": 50}, "data": {"output_size": 1000000}}, "restrictions": {"code_injection": {"enabled": true, "block_sql_injection_patterns": true}, "polyglot_output": {"format": "any"}}, "audit": {"log_events": {"polyglot_executed": false}}}'
run "$d" "$HELLO"
if [ "$RC" = 0 ] && grep -q HELLO_OK <<<"$OUT" && ! grep -q "$WARN_RE" <<<"$OUT"; then
    pass NE-00 "CONTROL: working siblings in the same sections draw no no-effect warning"
else
    fail NE-00 "no warning expected" "rc=$RC: $(grep "$WARN_RE" <<<"$OUT" | head -2 | tr '\n' ' ')"
fi

# A WARNED key as a config sets it and as the warning names it (A302): a
# per-language key's <lang_name> is javascript, and a switch listed by its
# ".enabled" leaf is set {"enabled": true} and named as the switch itself.
cfg_key()  { local k="${1//<lang_name>/javascript}"; k="${k//<name>/reviewer}"; printf '%s' "$k"; }
# The value that asks for the setting's effect (A321): an allow_ switch asks
# when it is false, an extension list when it names one, anything else at 1.
cfg_val()  { case "$1" in
    *.enabled) printf 'true' ;;
    *.allow_pipes|*.allow_redirects|*.allow_websockets|*.allow_raw_sockets|*.allow_hidden_files|*.allow_absolute_paths) printf 'false' ;;
    *.allowed_extensions) printf '[".txt"]' ;;
    *.require_explicit) printf 'true' ;;
    *) printf '1' ;; esac; }
warn_key() { local k; k="$(cfg_key "$1")"; printf '%s' "${k%.enabled}"; }

# --- NE-01: each, alone ---------------------------------------------------
bad=""; n=0
while read -r k; do
    [ -z "$k" ] && continue
    n=$((n+1)); d="$TEST_TMP/ne01_$n"; mk "$d" "$(json_with "$(cfg_key "$k")" "$(cfg_val "$k")")"
    run "$d" "$HELLO"
    names="$(warned_names)"; wk="$(warn_key "$k")"
    if [ "$names" != "$wk" ] || [ "$(grep -c "\"$wk\" $WARN_RE" <<<"$OUT")" != 1 ] || ! grep -q HELLO_OK <<<"$OUT"; then
        bad="$bad $k[rc=$RC named=$(tr '\n' ',' <<<"$names")]"
    fi
done <<<"$WARNED"
if [ -z "$bad" ]; then pass NE-01 "each of the $NW WARNED settings, set alone, is named by exactly one warning"
else fail NE-01 "a WARNED setting is not named by exactly one warning" "$bad"; fi

# --- NE-02: all at once ---------------------------------------------------
all="{}"
while read -r k; do
    [ -z "$k" ] && continue
    all="$(python3 -I -c '
import json, sys
o = json.loads(sys.argv[1]); cur = o; parts = sys.argv[2].split(".")
for p in parts[:-1]: cur = cur.setdefault(p, {})
cur[parts[-1]] = json.loads(sys.argv[3])
print(json.dumps(o))' "$all" "$(cfg_key "$k")" "$(cfg_val "$k")")"
done <<<"$WARNED"
d="$TEST_TMP/ne02"; mk "$d" "$all"; run "$d" "$HELLO"
got="$(warned_names)"; want="$(while read -r k; do [ -n "$k" ] && warn_key "$k" && echo; done <<<"$WARNED" | sort -u)"
if [ "$got" = "$want" ]; then pass NE-02 "all $NW at once: the warned names are exactly the baseline's WARNED group"
else fail NE-02 "warned names differ from the WARNED group" "$(diff <(echo "$want") <(echo "$got") | tr '\n' ' ' | cut -c1-300)"; fi

# --- NE-03: the shipped template ------------------------------------------
# Its "extends" names a file that is not shipped, so it is removed first
# (as test_nested_unknown_keys.sh does); nothing else changes.
d="$TEST_TMP/ne03"; mkdir -p "$d"
python3 -I -c '
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8")); j.pop("extends", None)
json.dump(j, open(sys.argv[2], "w", encoding="utf-8"), indent=1)' "$REPO/govern-template.json" "$d/govern.json"
run "$d" "$HELLO"
if grep -q HELLO_OK <<<"$OUT" && ! grep -q "$WARN_RE" <<<"$OUT"; then
    pass NE-03 "the shipped template runs Hello World with no no-effect warning"
elif ! grep -q HELLO_OK <<<"$OUT"; then
    unm NE-03 "the template did not run Hello World here (rc=$RC): $(tail -2 <<<"$OUT" | tr '\n' ' ' | cut -c1-160)"
else
    fail NE-03 "the template sets a no-effect setting" "$(grep "$WARN_RE" <<<"$OUT" | head -3 | tr '\n' ' ')"
fi

# --- NE-04: init presets --------------------------------------------------
bad=""
for preset in relaxed standard strict paranoid; do
    d="$TEST_TMP/ne04_$preset"; mkdir -p "$d"
    # `--governance-preset`: this arm used `--preset`, which init ignored
    # until A176 (Bundle 19), so all four runs wrote the one default config.
    (cd "$d" && "$NAAB" init --governance-preset "$preset" --governance </dev/null >/dev/null 2>&1)
    if [ ! -f "$d/govern.json" ]; then bad="$bad $preset[no govern.json]"; continue; fi
    hits="$(python3 -I - "$d/govern.json" <<PY
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
keys = """$WARNED
$MOVED""".split()
def found(o, parts):
    # <lang_name> stands for any language; a switch listed by its ".enabled"
    # leaf is found in either spelling (A302).
    if not parts: return True
    if not isinstance(o, dict): return parts == ["enabled"]
    p = parts[0]
    if p == "<lang_name>": return any(found(v, parts[1:]) for v in o.values())
    return p in o and found(o[p], parts[1:])
for k in keys:
    if found(j, k.split(".")): print(k)
PY
)"
    [ -n "$hits" ] && bad="$bad $preset[$(tr '\n' ',' <<<"$hits")]"
done
if [ -z "$bad" ]; then pass NE-04 "no init preset writes a setting from either step-3 group ($((NW+NM)) settings)"
else fail NE-04 "init writes a step-3 setting" "$bad"; fi

# --- NE-05: the warning tells the truth -----------------------------------
# truth ID WHAT CONTROL_EXTRA SUBJECT_EXTRA PROGRAM
#   the control config must refuse the program (exit 3); the subject config
#   must run it (exit 0) -- the setting changed nothing.
truth() {
    local id="$1" what="$2" cextra="$3" sextra="$4" prog="$5"
    local dc="$TEST_TMP/${id}_c" ds="$TEST_TMP/${id}_s"
    mk "$dc" "$cextra"; run "$dc" "$prog"; local crc=$RC cout="$OUT"
    if [ "$crc" != 3 ]; then
        fail "$id" "$what: the control did not refuse, so this harness cannot judge the setting" "rc=$crc: $(tail -2 <<<"$cout" | tr '\n' ' ' | cut -c1-160)"; return
    fi
    mk "$ds" "$sextra"; run "$ds" "$prog"
    if [ "$RC" = 0 ] && grep -q DONE <<<"$OUT"; then
        pass "$id" "$what: changes nothing (exit 0), while the control refuses the same program"
    else
        fail "$id" "$what: the warning says no check reads it, but the run changed" "rc=$RC: $(tail -2 <<<"$OUT" | tr '\n' ' ' | cut -c1-200)"
    fi
}

THREE='main {
  let a = <<javascript
1 + 1
>>
  let b = <<javascript
2 + 2
>>
  let c = <<javascript
3 + 3
>>
  print("DONE")
}'
truth NE-05a "limits.execution.total_executions: 1, three blocks" \
    '{"limits": {"execution": {"polyglot_blocks": 1}}}' \
    '{"limits": {"execution": {"total_executions": 1}}}' "$THREE"

INJ_SQL='main {
  let r = <<javascript
var user = "x";
var q = "SELECT * FROM t WHERE name = " + "'"'"'" + user;
q.length
>>
  print("DONE")
}'
INJ_OTHER='main {
  let r = <<javascript
var user = "x)(|(uid=*";
var q = "(uid=" + user + ")";
var t = "{{" + user + "}}";
var x = "//user[name=" + user + "]";
(q + t + x).length
>>
  print("DONE")
}'
# the control runs a different program (SQL) on purpose: it proves the
# injection check is live in this harness; the subject program is shaped like
# the three injections the switches name.
dc="$TEST_TMP/NE-05b_c"; mk "$dc" '{"restrictions": {"code_injection": {"enabled": true}}}'; run "$dc" "$INJ_SQL"
if [ "$RC" != 3 ]; then
    fail NE-05b "block_ldap/xpath/template_injection: the SQL control did not refuse, so this harness cannot judge the switches" "rc=$RC"
else
    ds="$TEST_TMP/NE-05b_s"; mk "$ds" '{"restrictions": {"code_injection": {"enabled": true, "block_ldap_injection": true, "block_xpath_injection": true, "block_template_injection": true}}}'
    run "$ds" "$INJ_OTHER"; rc_on=$RC
    ds2="$TEST_TMP/NE-05b_s2"; mk "$ds2" '{"restrictions": {"code_injection": {"enabled": true, "block_ldap_injection": false, "block_xpath_injection": false, "block_template_injection": false}}}'
    run "$ds2" "$INJ_OTHER"; rc_off=$RC
    if [ "$rc_on" = 0 ] && [ "$rc_off" = 0 ]; then
        pass NE-05b "block_ldap/xpath/template_injection: on and off run the same program alike (exit 0), while SQL concatenation is refused"
    else
        fail NE-05b "block_ldap/xpath/template_injection changed the run" "on=$rc_on off=$rc_off"
    fi
fi

SLOW='main {
  let r = <<javascript
var t = Date.now(); while (Date.now() - t < 2500) {}
1
>>
  print("DONE")
}'
truth NE-05c "polyglot.parallel.timeout_per_block: 1, a 2.5 s block" \
    '{"limits": {"timeout": {"per_block": 1}}}' \
    '{"polyglot": {"parallel": {"timeout_per_block": 1}}}' "$SLOW"

LINES='main {
  let r = <<javascript
"a,b,c,d,e,f,g,h"
>>
  print("DONE")
}'
truth NE-05d "polyglot.output.max_output_lines / restrictions.polyglot_output.max_size: 1" \
    '{"limits": {"data": {"output_size": 1}}}' \
    '{"polyglot": {"output": {"max_output_lines": 1}}, "restrictions": {"polyglot_output": {"max_size": 1}}}' "$LINES"

NOTJSON='main {
  let r = <<javascript
"this is not json"
>>
  print("DONE")
}'
truth NE-05e "require_json_pipe / require_structured / validate_json, a non-JSON string" \
    '{"restrictions": {"polyglot_output": "json"}}' \
    '{"polyglot": {"output": {"require_json_pipe": true}}, "restrictions": {"polyglot_output": {"format": "any", "require_structured": true, "validate_json": true}}}' "$NOTJSON"

# f: the audit trail
d="$TEST_TMP/ne05f"; mk "$d" '{"audit": {"level": "basic", "output_file": "audit.jsonl", "log_events": {"polyglot_executed": true, "checks_passed": true, "checks_failed": true}}}'
run "$d" "$THREE"
if [ "$RC" != 0 ] || [ ! -s "$d/audit.jsonl" ] || ! grep -q '"polyglot_executed"' "$d/audit.jsonl"; then
    fail NE-05f "audit.log_events.checks_*: the control entry (polyglot_executed) was not written, so this harness cannot judge the switches" "rc=$RC"
elif grep -qi '"event":"[a-z_]*check' "$d/audit.jsonl"; then
    fail NE-05f "the audit trail holds a check entry; the warning says it records none" "$(grep -i check "$d/audit.jsonl" | head -1 | cut -c1-200)"
else
    pass NE-05f "audit.log_events.checks_passed/failed: the trail holds no check entry, while polyglot_executed is written in the same run"
fi

# g: memory, through a child process
MEM='use process
main {
  let r = process.run("python3", ["-c", "b = bytearray(300 * 1024 * 1024); print(len(b) > 0)"])
  if r.get("exit_code", 1) == 0 { print("DONE") } else {
    print(r.get("stderr", ""))
    throw "child refused: " + string(r.get("exit_code", -1))
  }
}'
# The control must be refused BY THE CHILD'S ALLOCATION: its output must carry
# the child's own MemoryError. A refusal for any other reason (no python3, the
# interpreter itself failing under the limit) proves nothing about the limit.
dc="$TEST_TMP/ne05g_c"; mk "$dc" '{"runtime": {"memory_limit": 64}}'; run "$dc" "$MEM"; crc=$RC; cout="$OUT"
d0="$TEST_TMP/ne05g_0"; mk "$d0" ''; run "$d0" "$MEM"; zrc=$RC
if [ "$zrc" != 0 ]; then
    unm NE-05g "limits.memory.per_block_mb: the child cannot allocate 300 MB here even with no limit (rc=$zrc)"
elif [ "$crc" = 0 ]; then
    unm NE-05g "limits.memory.per_block_mb: runtime.memory_limit does not bind a child here (no rlimits)"
elif ! grep -q MemoryError <<<"$cout"; then
    unm NE-05g "limits.memory.per_block_mb: the runtime.memory_limit control was refused, but not by the child's allocation (rc=$crc: $(tail -2 <<<"$cout" | tr '\n' ' ' | cut -c1-160))"
else
    ds="$TEST_TMP/ne05g_s"; mk "$ds" '{"limits": {"memory": {"per_block_mb": 64}}}'; run "$ds" "$MEM"
    if [ "$RC" = 0 ]; then pass NE-05g "limits.memory.per_block_mb: 64 lets a child allocate 300 MB, while runtime.memory_limit: 64 does not"
    else fail NE-05g "limits.memory.per_block_mb changed the run" "rc=$RC: $(tail -2 <<<"$OUT" | tr '\n' ' ' | cut -c1-200)"; fi
fi

# =====================================================================
# A175(b), Bundle 19 PR 4: template keys the loader never parses.
# The record is template_retired_keys.txt: a WARNED line is "PATH ASK", the
# warning fires only for a value that asks for the effect; MOVED OUT keys
# draw no line at all. "*" is set as "shell", "[]" as a one-element array.
# =====================================================================
RETIRED="$SCRIPT_DIR/template_retired_keys.txt"
NR_RE='is not read -- nothing enforces it'
# Both of the validator's wordings: a top-level key and a nested one.
UNKNOWN_RE='Warning: Unknown key|is not a setting the engine reads'
rgroup() {  # HEADING-PREFIX -> the lines listed under it
    python3 -I - "$RETIRED" "$1" <<'PY'
import sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
on = False
out = []
for l in lines:
    if l.startswith("# --- "):
        on = l.startswith(sys.argv[2])
        continue
    if on and l.strip() and not l.startswith("#"):
        out.append(" ".join(l.split()))
sys.stdout.buffer.write(("\n".join(out) + "\n").encode("ascii"))
PY
}
RWARN="$(rgroup '# --- WARNED, never parsed')"
RQUIET="$(rgroup '# --- MOVED OUT, never parsed')"
NRW=$(grep -c . <<<"$RWARN"); NRQ=$(grep -c . <<<"$RQUIET")
if [ "$NRW" -lt 40 ] || [ "$NRQ" -lt 80 ]; then
    echo "  the retired-key groups were not found (warned=$NRW quiet=$NRQ)"; exit 1
fi
case "$RWARN$RQUIET" in
    *$'\r'*) echo "  a retired key carries a carriage return"; exit 1 ;;
esac

# json_at PATH VALUE [BASE_JSON] -> BASE with PATH set ("*" -> shell, "[]" -> [ {} ])
json_at() { python3 -I -c '
import json, sys
o = json.loads(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3] else {}
segs = sys.argv[1].split(".")
cur = o
for i, s in enumerate(segs[:-1]):
    s = "shell" if s == "*" else s
    nxt = segs[i + 1]
    if nxt == "[]":
        cur = cur.setdefault(s, [{}])[0]
        continue
    if s == "[]":
        continue
    cur = cur.setdefault(s, {})
last = "shell" if segs[-1] == "*" else segs[-1]
cur[last] = json.loads(sys.argv[2])
print(json.dumps(o))' "$1" "$2" "${3:-}"; }
shown_of() { sed -e 's/\.\*\./.shell./g' -e 's/\.\[\]\./[0]./g' <<<"$1"; }
ask_value()   { case "$1" in any) echo 1 ;; level) echo '"soft"' ;; true) echo true ;; false) echo false ;; positive) echo 5 ;; nonempty) echo '["x"]' ;; esac; }
quiet_value() { case "$1" in true) echo false ;; false) echo true ;; positive) echo 0 ;; nonempty) echo '[]' ;; *) echo "" ;; esac; }
not_read_names() { grep -o "\"[^\"]*\" $NR_RE" <<<"$OUT" | sed 's/^"\([^"]*\)".*/\1/' | sort -u; }

# --- NE-06: each WARNED key, asking, is named by exactly one warning ------
bad=""; n=0
while read -r k a; do
    [ -z "$k" ] && continue
    n=$((n+1)); d="$TEST_TMP/ne06_$n"; mk "$d" "$(json_at "$k" "$(ask_value "$a")")"
    run "$d" "$HELLO"
    want="$(shown_of "$k")"; names="$(not_read_names)"
    if [ "$names" != "$want" ] || [ "$(grep -c "$NR_RE" <<<"$OUT")" != 1 ] || ! grep -q HELLO_OK <<<"$OUT" \
       || grep -qE "$UNKNOWN_RE" <<<"$OUT" || grep -q "$WARN_RE" <<<"$OUT"; then
        bad="$bad $k[rc=$RC named=$(tr '\n' ',' <<<"$names")]"
    fi
done <<<"$RWARN"
if [ -z "$bad" ]; then pass NE-06 "each of the $NRW never-parsed WARNED keys, asking, is named by exactly one 'is not read' warning (and the program runs)"
else fail NE-06 "a never-parsed WARNED key is not named by exactly one warning" "$bad"; fi

# --- NE-07: the same keys at a value that asks for nothing draw none -----
bad=""; n=0; skipped=0
while read -r k a; do
    [ -z "$k" ] && continue
    v="$(quiet_value "$a")"; [ -z "$v" ] && { skipped=$((skipped+1)); continue; }
    n=$((n+1)); d="$TEST_TMP/ne07_$n"; mk "$d" "$(json_at "$k" "$v")"
    run "$d" "$HELLO"
    if grep -q "$NR_RE" <<<"$OUT" || grep -qE "$UNKNOWN_RE" <<<"$OUT" || ! grep -q HELLO_OK <<<"$OUT"; then
        bad="$bad $k=$v[rc=$RC]"
    fi
done <<<"$RWARN"
if [ -z "$bad" ]; then pass NE-07 "CONTROL: the same $n keys at a value that asks for nothing draw no warning ($skipped warn on presence alone)"
else fail NE-07 "a key that asks for nothing is warned about" "$bad"; fi

# --- NE-08: all at once ---------------------------------------------------
all="{}"
while read -r k a; do
    [ -z "$k" ] && continue
    all="$(json_at "$k" "$(ask_value "$a")" "$all")"
done <<<"$RWARN"
d="$TEST_TMP/ne08"; mk "$d" "$all"; run "$d" "$HELLO"
got="$(not_read_names)"; want="$(while read -r k a; do [ -n "$k" ] && shown_of "$k"; done <<<"$RWARN" | sort -u)"
if [ "$got" = "$want" ] && grep -q HELLO_OK <<<"$OUT"; then pass NE-08 "all $NRW at once: the warned names are exactly the record's never-parsed WARNED group"
else fail NE-08 "warned names differ from the record" "$(diff <(echo "$want") <(echo "$got") | tr '\n' ' ' | cut -c1-300)"; fi

# --- NE-09: the quiet group draws no line at all --------------------------
# Every MOVED OUT key at once (value 1). The keys stay known to the nested
# unknown-key validator (tools/config_known_keys.py reads this record), so a
# config an earlier naab-lang init wrote loads without noise. NE-09c is the
# control that this probe sees an unknown key when there is one.
# Values of the shape an earlier init wrote: a level key holds a level name and
# an enabled key a boolean (since A111 a number there refuses the config, and
# context_isolation's children are known keys now).
quiet_set() { case "$1" in *.enabled) echo true ;; *.level|*_level) echo '"advisory"' ;; *) echo 1 ;; esac; }
all="{}"
while read -r k; do
    [ -z "$k" ] && continue
    all="$(json_at "$k" "$(quiet_set "$k")" "$all")"
done <<<"$RQUIET"
d="$TEST_TMP/ne09"; mk "$d" "$all"; run "$d" "$HELLO"
if [ "$RC" = 0 ] && grep -q HELLO_OK <<<"$OUT" && ! grep -q "$NR_RE" <<<"$OUT" \
   && ! grep -q "$WARN_RE" <<<"$OUT" && ! grep -qE "$UNKNOWN_RE" <<<"$OUT"; then
    pass NE-09 "the $NRQ never-parsed MOVED OUT keys, all set, load with no warning and no unknown-key line"
else
    fail NE-09 "a MOVED OUT key draws a line" "rc=$RC: $(grep -E "$NR_RE|$WARN_RE|$UNKNOWN_RE" <<<"$OUT" | head -3 | tr '\n' ' ' | cut -c1-300)"
fi
d="$TEST_TMP/ne09c"; mk "$d" "$(json_at "$(head -1 <<<"$RQUIET" | sed 's/\.[^.]*$//').naab_not_a_key" 1 "$all")"; run "$d" "$HELLO"
if grep -qE "$UNKNOWN_RE" <<<"$OUT"; then pass NE-09c "CONTROL: a key nothing knows, beside them, draws an unknown-key line"
else fail NE-09c "the unknown-key probe saw nothing for a key nothing knows -- NE-09 proves nothing" "rc=$RC"; fi

# --- NE-10: init writes none of them --------------------------------------
bad=""
for preset in relaxed standard strict paranoid; do
    d="$TEST_TMP/ne10_$preset"; mkdir -p "$d"
    (cd "$d" && "$NAAB" init --governance-preset "$preset" --governance --taint \
        --languages python,javascript,shell,go,ruby,php,rust,cpp,csharp,nim </dev/null >/dev/null 2>&1)
    if [ ! -f "$d/govern.json" ]; then bad="$bad $preset[no govern.json]"; continue; fi
    hits="$(python3 -I - "$d/govern.json" <<PY
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
keys = [l.split()[0] for l in """$RWARN
$RQUIET""".splitlines() if l.strip()]
def has(n, segs):
    if not segs: return True
    s = segs[0]
    if isinstance(n, list): return any(has(e, segs[1:]) for e in n)
    if not isinstance(n, dict): return False
    return any(has(n[k], segs[1:]) for k in (list(n) if s == "*" else [s]) if k in n)
for k in keys:
    if has(j, k.split(".")): print(k)
PY
)"
    [ -n "$hits" ] && bad="$bad $preset[$(tr '\n' ',' <<<"$hits")]"
    (cd "$d" && "$NAAB" run /dev/null >/dev/null 2>&1); true
done
if [ -z "$bad" ]; then pass NE-10 "no init preset (every language, taint on) writes a never-parsed key ($((NRW+NRQ)) keys)"
else fail NE-10 "init writes a never-parsed key" "$bad"; fi

# --- NE-11: the hints name a setting that works ----------------------------
# a: imports.blocked_from is not read; imports.blocked refuses the module.
PYIMP='main {
  let r = <<python
from os import path
path.sep
>>
  print("DONE")
}'
d0="$TEST_TMP/ne11a_0"; mk "$d0" ''; run "$d0" "$PYIMP"
if [ "$RC" != 0 ] || ! grep -q DONE <<<"$OUT"; then
    unm NE-11a "imports.blocked_from: a python block does not run here with no restriction (rc=$RC)"
else
    truth NE-11a "languages.per_language.python.imports.blocked_from: [os:path]" \
        '{"languages": {"per_language": {"python": {"imports": {"blocked": ["os"]}}}}}' \
        '{"languages": {"per_language": {"python": {"imports": {"blocked_from": ["os:path"]}}}}}' "$PYIMP"
fi
# b: custom_rules[].multiline is not read; (?:^|\n) matches at a line start.
MLINE='main {
  let r = <<javascript
var a = 1;
let evil_call = 2;
a + evil_call
>>
  print("DONE")
}'
truth NE-11b "custom_rules[].multiline: true with a ^ anchor on line 2" \
    '{"custom_rules": [{"id": "ML", "name": "ml", "pattern": "(?:^|\\n)\\s*let evil_call", "languages": ["javascript"], "level": "hard", "message": "no"}]}' \
    '{"custom_rules": [{"id": "ML", "name": "ml", "pattern": "^\\s*let evil_call", "languages": ["javascript"], "level": "hard", "message": "no", "multiline": true}]}' "$MLINE"

# --- NE-12: cross-language verification runs on the tree-walker only (A342) ---
TW_RE='works only with --tree-walk'
vcfg() { echo '{"polyglot_optimization": {"verification": {'"$1"'}}}'; }
HELLO='main { print("DONE") }'
bad=""
for c in '"enabled": true|verification.enabled' \
         '"enabled": false, "drift_tracking": {"enabled": true}|verification.drift_tracking.enabled'; do
    d="$TEST_TMP/ne12a_${c##*|}"; mk "$d" "$(vcfg "${c%%|*}")"; run "$d" "$HELLO"
    n=$(grep -c "\"polyglot_optimization.${c##*|}\" $TW_RE" <<<"$OUT")
    [ "$n" -eq 1 ] && [ "$(grep -c "$TW_RE" <<<"$OUT")" -eq 1 ] && grep -q DONE <<<"$OUT" || bad="$bad ${c##*|}($n)"
done
if [ -z "$bad" ]; then pass NE-12a "verification and its drift tracking: one warning each, naming the key"
else fail NE-12a "a tree-walk-only setting is not named once" "$bad"; fi
bad=""
for c in '' '"enabled": false' '"enabled": false, "drift_tracking": {"enabled": false}'; do
    d="$TEST_TMP/ne12b_${#c}"; mk "$d" "$(vcfg "$c")"; run "$d" "$HELLO"
    grep -q "$TW_RE" <<<"$OUT" && bad="$bad {$c}"
    grep -q DONE <<<"$OUT" || bad="$bad {$c did not run}"
done
d="$TEST_TMP/ne12b_template"; mkdir -p "$d"
python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1],"rb")); j.pop("extends",None); sys.stdout.buffer.write(json.dumps(j).encode())' \
    "$REPO/govern-template.json" > "$d/govern.json"
echo "$HELLO" > "$d/t.naab"
T="$(cd "$d" && "$NAAB" run t.naab 2>&1)"
grep -q DONE <<<"$T" || bad="$bad template(did not run)"
grep -q "$TW_RE" <<<"$T" && bad="$bad template"
if [ -z "$bad" ]; then pass NE-12b "absent, false and the shipped template: no warning"
else fail NE-12b "a warning about a setting that asks for nothing" "$bad"; fi
d="$TEST_TMP/ne12c"; mkdir -p "$d"
echo '{"mode": "audit", "polyglot_optimization": {"verification": {"enabled": true, "enforcement_level": "advisory", "consensus_languages": ["python", "javascript"], "min_consensus": 2}}}' > "$d/govern.json"
printf 'main {\n  let r = <<python\n0.1 + 0.2\n>>\n  print("DONE")\n}\n' > "$d/t.naab"
TW="$(cd "$d" && "$NAAB" --tree-walk t.naab 2>&1)"; VM="$(cd "$d" && "$NAAB" t.naab 2>&1)"
if ! grep -q 'agree' <<<"$TW"; then unm NE-12c "the tree-walker compared nothing here (python and javascript are needed)"
elif grep -q DONE <<<"$VM" && ! grep -q 'agree' <<<"$VM" && grep -q "$TW_RE" <<<"$VM"; then
    pass NE-12c "the warning is true: compared with --tree-walk, not by the default engine"
else fail NE-12c "the default engine compared results, or did not warn" "$(tail -4 <<<"$VM")"; fi

echo
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
