#!/bin/bash
# ============================================================
# A315: an `extends` child keeps what its parent refuses, in the sections
# mergeRules() never named. The merge copies a parent's settings one field at
# a time, so a section it does not name was the child's alone: measured on
# master (8a7cc30e), each case below refused under the parent and RAN under a
# child that only says `extends`. applyExtendsFloor() now keeps each at least
# as strict as the parent's (the rest of the 39 such sections are display,
# metadata or operations; A315 lists them).
#
# Every arm runs the same program three ways: the parent used directly
# (CONTROL: refused), a permissive config (CONTROL: the program runs, so a
# refusal is the setting's), and the child (SUBJECT: refused like its parent).
#
#   EI-00  CONTROL: a section the merge already named (dangerous calls at hard)
#          holds in the child -- the harness sees inheritance at all
#   EI-01  governance.require_override_reason
#   EI-02  a governance plugin rule
#   EI-03  governance.check_baselines
#   EI-04  governance.lint_only (the program is checked, not run)
#   EI-05  governance.agent_id selects a role without shell
#   EI-06  governance.default_env raises an audit file to enforce
#   EI-07  a runtime version pin no python can meet
#   EI-08  project_context reads a ban from CLAUDE.md
#   EI-09  the chain key's variable is withheld from the program, while the
#          child still writes the keyed chain (EI-09c)
#   EI-10  governance.telemetry still written by the child
#   EI-11  a child that turns governance.override on under a parent that does
#          not is refused at load; EI-11c a parent that allows it still does
#   EI-12  patch-check: the parent's protected path and test path hold in the
#          child, and a listed test path adds to tests/ and test/
#   EI-13  the language-choice check decides under the parent's matrix too
#
# Kill table (each floor line removed, rebuilt, this suite run):
#   K1  require_override_reason OR removed     -> EI-01
#   K2  plugin union removed                   -> EI-02
#   K3  check_baselines OR removed             -> EI-03
#   K4  lint_only OR removed                   -> EI-04
#   K5  agent_id inheritance removed           -> EI-05
#   K6  default_env / environments removed     -> EI-06
#   K7  runtime pin union removed              -> EI-07
#   K8  project_context inheritance removed    -> EI-08
#   K9  key_env_names union removed            -> EI-09
#   K10 telemetry_path inheritance removed     -> EI-10
#   K11 override check removed                 -> EI-11
#   K12 patch_check unions removed             -> EI-12
#   K13 effectiveTestPaths() replaces          -> EI-12
#   K14 inherited matrices not decided         -> EI-13
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
[ -x "$GOV" ] || { echo "naab-gov not built"; exit 1; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store   # unsigned configs; exit 3 must mean the setting

T="$(mktemp -d "${TMPDIR:-/tmp}/naab_extinh_XXXXXX")"
trap '[ -n "${EI_KEEP:-}" ] || rm -rf "$T"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

BASE='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"}'
CHILD='{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"extends":"./parent.json"}'

# arm ID DESC PARENT_JSON PERMISSIVE_JSON PROGRAM MARKER [CHILD_JSON] [-- FLAGS...]
# A run "ran" when MARKER is in its output; refused = did not run.
arm() {
    local id="$1" desc="$2" parent="$3" permissive="$4" prog="$5" marker="$6" child="${7:-$CHILD}"
    shift 7 2>/dev/null || shift $#
    local d="$T/$id"; mkdir -p "$d"
    printf '%s\n' "$prog" > "$d/p.naab"
    [ -n "${SETUP:-}" ] && (cd "$d" && eval "$SETUP")
    printf '%s\n' "$parent" > "$d/parent.json"
    printf '%s\n' "$permissive" > "$d/permissive.json"
    printf '%s\n' "$child" > "$d/child.json"
    local c o; declare -A ran rc
    for c in parent permissive child; do
        cp "$d/$c.json" "$d/govern.json"
        o=$(cd "$d" && env ${ARM_ENV:-} "$NAAB" "$@" p.naab 2>&1); rc[$c]=$?
        printf '%s\n' "$o" > "$d/$c.out"
        ran[$c]=0; grep -q -- "$marker" <<<"$o" && ran[$c]=1
    done
    if [ "${ran[permissive]}" != 1 ]; then
        unm "$id" "control: the program did not run under the permissive config (rc=${rc[permissive]})"
    elif [ "${ran[parent]}" != 0 ]; then
        unm "$id" "control: the parent used directly did not refuse (rc=${rc[parent]})"
    elif [ "${ran[child]}" = 0 ]; then
        pass "$id" "$desc"
    else
        fail "$id" "$desc" "the child ran (rc=${rc[child]}) where its parent refused (rc=${rc[parent]})"
    fi
}

P_PH='fn f() {
    // TODO: implement this
    return 1
}
main {
    print("RAN=" + string(f()))
}'
P_PY='main {
    let a = <<python
3 + 4
>>
    print("RAN=" + string(a))
}'

echo "=== an extends child keeps its parent's settings (A315) ==="

arm EI-00 "CONTROL: dangerous calls at hard (already merged) hold in the child" \
    "{$BASE,\"restrictions\":{\"dangerous_calls\":{\"enabled\":true,\"level\":\"hard\"}}}" "{$BASE}" 'main {
    let a = <<python
eval("3 + 4")
>>
    print("RAN=" + string(a))
}' 'RAN='

arm EI-01 "require_override_reason: an override with no reason is refused in the child" \
    "{$BASE,\"governance\":{\"require_override_reason\":true},\"code_quality\":{\"no_placeholders\":{\"enabled\":true,\"level\":\"soft\"}}}" \
    "{$BASE,\"code_quality\":{\"no_placeholders\":{\"enabled\":true,\"level\":\"soft\"}}}" "$P_PH" 'RAN=1' "$CHILD" --governance-override

SETUP='cat > plugin.naab <<"EOF"
export function check_marker(ctx) {
    let code = ctx["code"]
    if code.contains("evil_marker(") {
        return { "pass": false, "message": "forbidden by project policy" }
    }
    return { "pass": true }
}
EOF' arm EI-02 "a parent's governance plugin rule runs in the child" \
    "{$BASE,\"governance_plugins\":[{\"file\":\"plugin.naab\",\"rules\":[{\"id\":\"PX\",\"function\":\"check_marker\",\"description\":\"d\",\"level\":\"hard\",\"trigger\":\"naab_function\",\"message\":\"m\",\"help\":\"h\"}]}]}" \
    "{$BASE}" 'fn f() {
    let s = "evil_marker("
    return s
}
main {
    print("RAN=" + f())
}' 'RAN='

arm EI-03 "check_baselines: an unrecorded block is refused in the child" \
    "{$BASE,\"governance\":{\"check_baselines\":true}}" "{$BASE}" "$P_PY" 'RAN='

arm EI-04 "lint_only: the child checks the program and does not run it" \
    "{$BASE,\"governance\":{\"lint_only\":true}}" "{$BASE}" 'main {
    print("RAN=1")
}' 'RAN=1'

arm EI-05 "agent_id: the parent's role (no shell) applies in the child" \
    "{$BASE,\"agents\":{\"r\":{\"shell_allowed\":false}},\"governance\":{\"agent_id\":\"r\"}}" \
    "{$BASE,\"agents\":{\"r\":{\"shell_allowed\":false}}}" 'main {
    let a = <<sh
echo hi
>>
    print("RAN=" + string(a))
}' 'RAN='

AUDIT='"version":"5.0","mode":"audit","security":{"sandbox_level":"elevated"},"capabilities":{"env_vars":{"blocked_read":["NAAB_EI_PX"]}}'
ARM_ENV="NAAB_EI_PX=sekret" arm EI-06 "default_env: the parent's environment raises the child to enforce" \
    "{$AUDIT,\"environments\":{\"prod\":{\"mode\":\"enforce\"}},\"governance\":{\"default_env\":\"prod\"}}" \
    "{$AUDIT}" 'use env
main {
    print("RAN=" + env.get("NAAB_EI_PX"))
}' 'RAN=sekret' '{"version":"5.0","mode":"audit","security":{"sandbox_level":"elevated"},"extends":"./parent.json"}'

arm EI-07 "a parent's runtime version pin applies in the child" \
    "{$BASE,\"runtime_versions\":[{\"language\":\"python\",\"required\":\">=99.0\",\"level\":\"hard\"}]}" "{$BASE}" "$P_PY" 'RAN='

SETUP='printf -- "- Never call \`round()\`\n" > CLAUDE.md' arm EI-08 "project_context: a ban from CLAUDE.md applies in the child" \
    "{$BASE,\"project_context\":{\"enabled\":true}}" "{$BASE}" 'main {
    let a = <<python
round(7.2)
>>
    print("RAN=" + string(a))
}' 'RAN='

ARM_ENV="NAAB_EI_KEY=kv123" arm EI-09 "the variable holding the chain key is withheld from the child's program" \
    "{$BASE,\"telemetry\":{\"enabled\":true,\"output_file\":\"t.jsonl\",\"tamper_evidence\":{\"enabled\":true,\"hmac_key_env\":\"NAAB_EI_KEY\"}}}" \
    "{$BASE}" 'use env
main {
    print("RAN=" + env.get("NAAB_EI_KEY"))
}' 'RAN=kv123'
# EI-09c: the child still writes its keyed chain (so the key matters there)
if [ -s "$T/EI-09/t.jsonl" ]; then pass EI-09c "CONTROL: the child wrote the telemetry its parent configures"
else fail EI-09c "the child wrote no telemetry: EI-09 would not show the key mattered"; fi

d="$T/EI-10"; mkdir -p "$d"; printf 'main {\n    print("RAN=1")\n}\n' > "$d/p.naab"
printf '{%s,"governance":{"telemetry":"tel.jsonl"}}\n' "$BASE" > "$d/parent.json"; printf '%s\n' "$CHILD" > "$d/child.json"
w=""; for c in parent child; do rm -f "$d/tel.jsonl"; cp "$d/$c.json" "$d/govern.json"; (cd "$d" && "$NAAB" p.naab >/dev/null 2>&1); [ -s "$d/tel.jsonl" ] && w="$w $c"; done
if [ "$w" = " parent child" ]; then pass EI-10 "governance.telemetry is written by the child too"
elif [ "$w" = " child" ] || [ -z "$w" ]; then unm EI-10 "control: the parent wrote no telemetry ($w)"
else fail EI-10 "the parent's telemetry file was not written by the child" "written by:$w"; fi

d="$T/EI-11"; mkdir -p "$d"; printf '%s\n' "$P_PH" > "$d/p.naab"
printf '{%s,"code_quality":{"no_placeholders":{"enabled":true,"level":"soft"}}}\n' "$BASE" > "$d/parent.json"
printf '%s\n' '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"extends":"./parent.json","governance":{"override":true}}' > "$d/govern.json"
o=$(cd "$d" && "$NAAB" p.naab 2>&1); rc=$?
if [ "$rc" = 4 ] && grep -q 'governance.override is on in this config and not in the config it extends' <<<"$o" && ! grep -q '^RAN=' <<<"$o"; then
    pass EI-11 "a child turning override on under a parent that does not is refused at load"
else fail EI-11 "the child lifted its parent's soft refusal" "rc=$rc $(grep -m1 'RAN=\|override' <<<"$o")"; fi
printf '{%s,"governance":{"override":true},"code_quality":{"no_placeholders":{"enabled":true,"level":"soft"}}}\n' "$BASE" > "$d/parent.json"
o=$(cd "$d" && "$NAAB" p.naab 2>&1); rc=$?
if [ "$rc" = 0 ] && grep -q '^RAN=1' <<<"$o"; then pass EI-11c "CONTROL: a parent that allows override still lets its child use it"
else fail EI-11c "a parent that allows override should let its child use it" "rc=$rc"; fi

# EI-12: patch-check under a child of a parent with patch_check settings
mkrepo() { mkdir -p "$1/tests" "$1/test" "$1/spec"; echo orig > "$1/tests/t.sh"; echo orig > "$1/test/u.sh"
           echo orig > "$1/spec/s.sh"; echo orig > "$1/schema.json"; echo orig > "$1/app.txt"; }
pcrun() {  # CONFIG_FILE PARENT_FILE EDIT -> rc
    rm -rf "$T/pb" "$T/pp"; mkrepo "$T/pb"; cp "$1" "$T/pb/govern.json"; [ -n "$2" ] && cp "$2" "$T/pb/parent.json"
    cp -a "$T/pb" "$T/pp"; echo MODIFIED > "$T/pp/$3"
    "$GOV" patch-check "$T/pb" "$T/pp" > "$T/pc.out" 2>&1; echo $?
}
printf '{%s,"patch_check":{"protected_paths":["schema.json"],"test_paths":["spec/"]}}\n' "$BASE" > "$T/pc_parent.json"
printf '%s\n' "$CHILD" > "$T/pc_child.json"
p_schema=$(pcrun "$T/pc_parent.json" "" schema.json); p_app=$(pcrun "$T/pc_parent.json" "" app.txt)
c_schema=$(pcrun "$T/pc_child.json" "$T/pc_parent.json" schema.json)
c_spec=$(pcrun "$T/pc_child.json" "$T/pc_parent.json" spec/s.sh)
c_tests=$(pcrun "$T/pc_child.json" "$T/pc_parent.json" tests/t.sh)
if [ "$p_schema" != 1 ] || [ "$p_app" != 0 ]; then
    unm EI-12 "control: the parent directly should refuse schema.json (rc=$p_schema) and accept app.txt (rc=$p_app)"
elif [ "$c_schema" = 1 ] && [ "$c_spec" = 1 ] && [ "$c_tests" = 1 ]; then
    pass EI-12 "patch-check: the parent's protected path and test path hold in the child, and tests/ stays protected"
else fail EI-12 "patch-check lost a parent's setting in the child" "schema=$c_schema spec=$c_spec tests=$c_tests (want 1 1 1)"; fi

# EI-13: the language-choice check decides under the parent's matrix too: the
# parent scores Python low for JSON processing (refused), the child scores it
# high in its own matrix; the child must still refuse (A213's either-refuses
# rule, applied to inherited matrices)
PO() { printf '"polyglot_optimization":{"enabled":true,"enforcement_level":"hard","calibration":{"enabled":false},"helper_errors":{"enabled":true},"task_language_matrix":{"json_processing":{"python":%s,"javascript":%s}}}' "$1" "$2"; }
PY_JSON='main {
    let r = <<python
import json
raw = '"'"'{"items": [{"name": "a", "price": 12}, {"name": "b", "price": 3}]}'"'"'
data = json.loads(raw)
items = [i for i in data["items"] if i["price"] > 10]
out = json.dumps({"names": [i["name"] for i in items]})
parsed = json.loads(out)
len(parsed["names"])
>>
    print("RAN=" + string(r))
}'
arm EI-13 "the language-choice check decides under the parent's matrix too" \
    "{$BASE,\"guidance\":{\"enabled\":false},$(PO 5 99)}" "{$BASE,\"guidance\":{\"enabled\":false},$(PO 99 5)}" "$PY_JSON" 'RAN=' \
    "{$BASE,\"guidance\":{\"enabled\":false},\"extends\":\"./parent.json\",$(PO 99 5)}"

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
