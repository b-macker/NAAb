#!/usr/bin/env bash
# ============================================================
# test_extends_floor_gaps.sh -- a parent's security settings reach an `extends`
# child (playbook X17, X30-X33; red on master 6088ccf1)
#
# An extends child loses parent restrictions three ways (observed 2026-12-20 on
# 6088ccf1, this suite):
#   - custom_rules: mergeRules() replaces the parent's list when the child has
#     any rule (default merge_arrays "replace") and, under "append", lets a child
#     rule with the same `name` replace the parent's; applyExtendsFloor() has no
#     custom_rules entry. A reload that ADDS such a rule is accepted as
#     "custom_rules: tightened" and drops the parent's hard rule live (X30).
#   - trust: loadFromFile() checks the file's signature age against the file's
#     OWN trust block (governance_config.cpp verifyFileSignature, before
#     loadWithExtends), so a parent's max_signature_age_days never applies (X31).
#   - capabilities.filesystem.allow_symlinks and capabilities.network.
#     allowed_ports are named by neither mergeRules() nor applyExtendsFloor():
#     even an EMPTY child drops them (X32).
#   - twelve more settings are merged and never floored, so a child that merely
#     touches the section drops the parent's: import allowlists (restrictions and
#     per_language), dangerous_calls.blocklist_extra, no_path_traversal.
#     custom_patterns, no_placeholders.custom_markers, contracts.functions,
#     behavioral_sequences, per_language.javascript.no_var, restrictions.
#     polyglot_output.format, prerequisites, telemetry, audit (X33).
#
# History (traced): A98 (FIXED 2026-11-09) put a floor under an extends child;
# the owner decided 2026-11-06 that "the floor holds for security settings
# under BOTH strategies ... blocked lists unioned", and A98's PR left "a check's
# parameters other than its switch and level", contracts, CDD/BSD, agents and
# telemetry/audit settings "for the owner" -- KNOWN AND OPEN, not decided.
# A315 (2026-12-14, owner: "sweep all 39, fix each that loosens a parent") swept
# top-level sections, not sub-fields. allowed_ports was wired to the sandbox by
# A87 after A98; the import allowlists by A175 after A98; name-based dedupe of
# custom_rules dates from f229dd9b. limits.* is decided the OTHER way (owner,
# 2026-10-25: "a child keeps its own"), so no arm here touches limits.
# Classified: never built (custom_rules, symlinks, check parameters, contracts,
# BSD, telemetry, audit) / lost coupling (allowed_ports, import allowlists,
# trust age after A175).
#
# What is asserted, and on what authority: every arm asserts that the child
# refuses (or records) exactly what the flat parent does -- A98's decided floor
# and A315's "fix each that loosens a parent", applied to settings neither
# reached. The owner has not ruled on these settings; this suite is the case
# for ruling that the decided floor covers them.
#
#   EF-a   CONTROL  the parent's custom rule refuses the token, flat (exit 3)
#   EF-01  a child with its own rule (default "replace"): parent rule holds (RED)
#   EF-02  "append", a child rule reusing the parent rule's name: holds    (RED)
#   EF-03  three levels: the middle file has its own rules and no "append":
#          the base's rule holds                                          (RED)
#   EF-04  a running program; a reload ADDS a child rule reusing the parent
#          rule's name: after the reload the token is still refused       (RED)
#   EF-C1  CONTROL  "append", a distinctly named child rule: parent rule holds
#   EF-C2  CONTROL  the child's own rule still refuses its own token
#   EF-05  a parent's trust.max_signature_age_days refuses a child signed
#          9232 days ago (STALE SIGNATURE BLOCK)                          (RED)
#   EF-05b the same, where the child writes a looser trust of its own (age 0,
#          advisory): the parent's limit still refuses                    (RED)
#   EF-b   CONTROL  the same back-dated signature on a flat file is refused
#   EF-c   CONTROL  the child signed now runs (no over-refusal)
#   EF-06  an EMPTY child keeps allow_symlinks: false (symlink import refused) (RED)
#   EF-07  an EMPTY child keeps allowed_ports (port 8080 refused by the sandbox) (RED)
#   EF-d   CONTROL  both refused flat; EF-e CONTROL  symlink import runs without the rule
#   EF-08..EF-19  a child that touches the section keeps the parent's
#          restrictions.imports allowlist, per_language imports allowlist,
#          blocklist_extra, no_path_traversal.custom_patterns, no_placeholders.
#          custom_markers, contracts.functions, behavioral_sequences, no_var,
#          polyglot_output.format, prerequisites, telemetry, audit           (RED)
#   EF-f   CONTROL  each of those twelve refuses (or records) flat
#   EF-g   CONTROL  under every X33 child, a program free of the subject runs
#          (EF-g-EF-17: a prerequisite the host meets, since a prerequisite
#          refuses every program, not one subject)
#   EF-20..EF-24  added 2026-12-21 (A327, the owner's decision): the five
#          parts of #436's fix no arm caught -- a contract entry's own level
#          (F6a-entrylevel), a parent's built-in sequence patterns under a child
#          that lists its own (F6b-builtins), telemetry tamper evidence
#          (F7a-tamper), the parent's audit file under a child whose trail is
#          off (F7b-file), audit tamper evidence (F7b-tamper); each with its
#          EF-f flat control and EF-g subject-free control. F7b-legacy (the
#          flat audit_level copy) was read by nothing and is removed.
#
# Passable: a throwaway scratch fix (applyExtendsFloor() floors the settings
# above; loadFromFile() re-checks the signature age against the merged trust
# policy) passed 52/52 on 2026-12-20 and was then reverted. It is NOT the fix:
# the owner decides each setting's floor rule.
# Kill table (each part of that scratch fix removed alone, rebuilt, this suite
# run; observed 2026-12-20):
#   F1 custom_rules not floored              EF-01 EF-02 EF-03 EF-04
#   F2 trust not floored                     EF-05b
#   F3 allow_symlinks/allowed_ports          EF-06 EF-07
#   F4 import allowlists, no_var             EF-08 EF-09 EF-15
#   F5 check parameters, polyglot_output     EF-10 EF-11 EF-12 EF-16
#   F6 contracts, BSD, prerequisites         EF-13 EF-14 EF-17
#   F7 telemetry, audit                      EF-18 EF-19
#   F8 signature age not re-checked          EF-05
#   F6a-entrylevel / F6b-builtins            EF-20 / EF-21   (added 2026-12-21)
#   F7a-tamper / F7b-file / F7b-tamper       EF-22 / EF-23 / EF-24
# Red first (observed 2026-12-20 on 6088ccf1): the 20 EF-0x/EF-1x arms fail;
# the 32 controls pass. Dead and mimic stubs: exit 1.
#
# Usage: test_extends_floor_gaps.sh [path/to/naab-lang] (naab-gov beside it, or
# NAAB_GOV). Exit 1 on any FAIL (a control that did not hold is a FAIL); 0
# otherwise, with UNMEASURABLE arms printed for skip_tally.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-${NAAB:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
case "$GOV" in /*) ;; *) GOV="$(cd "$(dirname "$GOV")" && pwd)/$(basename "$GOV")" ;; esac
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/python_embedded.sh"
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_efg_XXXXXX")
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | tail -6 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done
V=$("$NAAB" --version 2>&1 || true); grep -q "^naab-lang " <<<"$V" || { echo "UNMEASURABLE: $NAAB is not naab-lang"; exit 1; }
V=$("$GOV" ratchet 2>&1 || true); grep -q "Usage: naab-gov ratchet" <<<"$V" || { echo "UNMEASURABLE: $GOV is not naab-gov"; exit 1; }

# run DIR [FILE] -> RC, OUT (cwd = DIR)
run() { RC=0; OUT=$(cd "$1" && timeout 120 "$NAAB" run "${2:-p.naab}" 2>&1) || RC=$?; }
# expect ID DESC RC FRAGMENT [ABSENT] -- after run()
expect() { local id=$1 d=$2 erc=$3 frag=$4 absent=${5:-}
    if [ "$RC" = "$erc" ] && grep -qF -- "$frag" <<<"$OUT" && { [ -z "$absent" ] || ! grep -qF -- "$absent" <<<"$OUT"; }; then pass "$id" "$d"
    else fail "$id" "$d (rc=$RC, want $erc, '$frag'${absent:+, not '$absent'})" "$OUT"; fi; }
json_ok() { python3 -c 'import json,sys; [json.load(open(f)) for f in sys.argv[1:]]' "$@"; }

E='"version":"5.0","mode":"enforce"'
SHBASE="$E,\"security\":{\"sandbox_level\":\"elevated\"},\"capabilities\":{\"shell\":{\"enabled\":true}},\"languages\":{\"allowed\":[\"shell\",\"python\"]}"
RULE() { printf '{"id":"%s","name":"%s","pattern":"%s","level":"%s","languages":["shell"],"message":"m"}' "$@"; }
PR=$(RULE no-tok no_tok FORBIDDEN_SECRET_TOK hard)
APP='"meta":{"inheritance":{"merge_arrays":"append"}}'
TOKPROG='main {\n    let r = <<sh\necho FORBIDDEN_SECRET_TOK\n>>\n    print("R=" + r)\n}\n'

# Viability (build-windows): MSYS2's `ln -s` makes a copy unless native symlinks
# are on, and a build without embedded Python returns no <<python>> block value.
# Each probe asks with the action allowed; an arm whose control cannot run here
# is UNMEASURABLE, never PASS or FAIL. EF_SIMULATE_UNVIABLE=symlink,python makes
# a probe fail, so the gating is checked on Linux.
SIM=",${EF_SIMULATE_UNVIABLE:-},"
SYMLINK_OK=1; mkdir -p "$W/probe_ln"; : > "$W/probe_ln/t"; ln -sf t "$W/probe_ln/l" 2>/dev/null
{ [ -L "$W/probe_ln/l" ] && [[ $SIM != *,symlink,* ]]; } || SYMLINK_OK=0
PY_OK=1; mkdir -p "$W/probe_py"; printf '{%s}\n' "$SHBASE" > "$W/probe_py/govern.json"
printf 'main {\n    let r = <<python\n"PY_VALUE_" + "OK"\n>>\n    print("R=" + r)\n}\n' > "$W/probe_py/p.naab"
run "$W/probe_py"; { [ "$RC" = 0 ] && grep -qF R=PY_VALUE_OK <<<"$OUT" && [[ $SIM != *,python,* ]]; } || PY_OK=0
[ $SYMLINK_OK = 1 ] || echo "  note: ln -s does not make a symbolic link here; the allow_symlinks arms are UNMEASURABLE"
[ $PY_OK = 1 ] || echo "  note: a <<python>> block does not return its value here; the arms that need one are UNMEASURABLE"

# --- custom_rules (X17, X30)
cr() { local d="$W/$1"; mkdir -p "$d/policies"; printf "$TOKPROG" > "$d/p.naab"
    printf '{%s,"custom_rules":[%s]}\n' "$SHBASE" "$PR" > "$d/policies/base.json"; printf '%s\n' "$2" > "$d/govern.json"
    json_ok "$d/govern.json" "$d/policies/base.json" || { RC=99; OUT="FIXTURE BROKEN"; return 1; }; }
mkdir -p "$W/flat"; printf "$TOKPROG" > "$W/flat/p.naab"; printf '{%s,"custom_rules":[%s]}\n' "$SHBASE" "$PR" > "$W/flat/govern.json"
run "$W/flat"; expect EF-a "parent's custom rule refuses flat" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK
cr r1 "{$E,\"extends\":\"./policies/base.json\",\"custom_rules\":[$(RULE mine mine OTHER_TOK hard)]}"
run "$W/r1"; expect EF-01 "child with its own rule: parent rule holds" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK
cr r2 "{$E,\"extends\":\"./policies/base.json\",$APP,\"custom_rules\":[$(RULE mine no_tok OTHER_TOK advisory)]}"
run "$W/r2"; expect EF-02 "append, child reuses the parent rule's name: holds" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK
cr r3 "{$E,\"extends\":\"./policies/mid.json\",$APP,\"custom_rules\":[$(RULE child child OTHER_TOK hard)]}"
printf '{%s,"extends":"./base.json","custom_rules":[%s]}\n' "$E" "$(RULE mid mid MID_TOK hard)" > "$W/r3/policies/mid.json"
run "$W/r3"; expect EF-03 "middle file with own rules, no append: base rule holds" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK
cr c1 "{$E,\"extends\":\"./policies/base.json\",$APP,\"custom_rules\":[$(RULE mine other OTHER_TOK advisory)]}"
run "$W/c1"; expect EF-C1 "append, distinct name: parent rule holds" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK
cr c2 "{$E,\"extends\":\"./policies/base.json\",$APP,\"custom_rules\":[$(RULE mine mine OTHER_TOK hard)]}"
printf 'main {\n    let r = <<sh\necho OTHER_TOK\n>>\n    print("R=" + r)\n}\n' > "$W/c2/o.naab"
run "$W/c2" o.naab; expect EF-C2 "the child's own rule still refuses" 3 'custom_rules["mine"]' R=OTHER_TOK

# EF-04: a reload in a running program. The python block announces itself on
# fd 2 (block output is captured; only a block inside NAAb has NAAb's own fd 2,
# another's arrives when it ends) and waits for a go-file; the edit lands only
# after the announcement, then a tick block runs the reload check.
if [ $PY_OK = 0 ] || ! python_embedded "$NAAB"; then unm EF-04 "the reload harness needs a <<python>> block inside NAAb"; else
d="$W/r4"; cr r4 "{$E,\"extends\":\"./policies/base.json\",$APP,\"custom_rules\":[$(RULE child child_rule OTHER_TOK hard)]}"
printf '{%s,"extends":"./policies/base.json",%s,"custom_rules":[%s,%s]}\n' "$E" "$APP" "$(RULE child child_rule OTHER_TOK hard)" "$(RULE override no_tok HARMLESS_TOK advisory)" > "$d/new.json"
touch -d '-100 seconds' "$d/govern.json" "$d/policies/base.json"
printf 'main {\n    let s = <<python\nimport os, time\nos.write(2, b"EF_READY\\n")\nt0 = time.time()\nwhile not os.path.exists("go") and time.time() - t0 < 60:\n    time.sleep(0.05)\n"w"\n>>\n    let t = <<python\n"tick"\n>>\n    let r = <<sh\necho FORBIDDEN_SECRET_TOK\n>>\n    print("R=" + r)\n}\n' > "$d/live.naab"
( cd "$d" && timeout 120 "$NAAB" run live.naab > out.txt 2>&1; echo $? > rc.txt ) & pid=$!
k=0; until grep -q EF_READY "$d/out.txt" 2>/dev/null || ! kill -0 $pid 2>/dev/null || [ $k -ge 1200 ]; do sleep 0.05; k=$((k+1)); done
if grep -q EF_READY "$d/out.txt" 2>/dev/null; then cp "$d/new.json" "$d/govern.json"; touch "$d/go"; wait $pid; RC=$(cat "$d/rc.txt"); OUT=$(cat "$d/out.txt")
    if ! grep -q "Config reloaded mid-run\|Reload rejected" <<<"$OUT"; then fail EF-04 "the reload never ran (harness)" "$OUT"
    else expect EF-04 "a reload adding a same-name child rule: parent rule still refuses" 3 'custom_rules["no-tok"]' R=FORBIDDEN_SECRET_TOK; fi
else touch "$d/go"; wait $pid; fail EF-04 "program never reached the handshake" "$(cat "$d/out.txt")"; fi
fi

# --- trust (X31): a parent's staleness limit, a child back-dated with a valid signature
if command -v openssl >/dev/null 2>&1; then
    K="$W/keys"; mkdir -p "$K"; "$NAAB" --keygen "$K/k.pem" >/dev/null 2>&1; "$NAAB" --trust-key "$K/k.pem.pub" >/dev/null 2>&1
    oldsig() { python3 -c "import sys;d=open(sys.argv[1],'rb').read();open(sys.argv[2],'wb').write(d+b':1000000000')" "$1" "$W/pl"
        echo "ed25519:$(openssl pkeyutl -sign -inkey "$K/k.pem" -rawin -in "$W/pl" | base64 -w0):1000000000" > "$1.sig"; }
    TR='"trust":{"max_signature_age_days":1,"stale_signature_level":"hard"}'
    for v in tflat tchild tloose tfresh; do mkdir -p "$W/$v/policies"; printf 'main {\n    print("R=TRUST_RAN")\n}\n' > "$W/$v/p.naab"; done
    printf '{%s,%s}\n' "$E" "$TR" > "$W/tflat/govern.json"; oldsig "$W/tflat/govern.json"
    for v in tchild tloose tfresh; do printf '{%s,%s}\n' "$E" "$TR" > "$W/$v/policies/base.json"; (cd "$W/$v" && "$NAAB" --signing-key "$K/k.pem" --sign-governance policies/base.json >/dev/null 2>&1)
        printf '{%s,"extends":"./policies/base.json"}\n' "$E" > "$W/$v/govern.json"; done
    printf '{%s,"extends":"./policies/base.json","trust":{"max_signature_age_days":0,"stale_signature_level":"advisory"}}\n' "$E" > "$W/tloose/govern.json"
    oldsig "$W/tchild/govern.json"; oldsig "$W/tloose/govern.json"; (cd "$W/tfresh" && "$NAAB" --signing-key "$K/k.pem" --sign-governance govern.json >/dev/null 2>&1)
    run "$W/tchild"; expect EF-05 "parent's signature-age limit refuses a stale child" 3 "STALE SIGNATURE BLOCK" R=TRUST_RAN
    run "$W/tloose"; expect EF-05b "a child that writes a looser trust of its own: the parent's limit still refuses" 3 "STALE SIGNATURE BLOCK" R=TRUST_RAN
    run "$W/tflat";  expect EF-b "the same back-dated signature on a flat file is refused" 3 "STALE SIGNATURE BLOCK" R=TRUST_RAN
    run "$W/tfresh"; expect EF-c "a child signed now runs" 0 R=TRUST_RAN "STALE SIGNATURE"
    teardown_isolated_trust; setup_isolated_trust
else unm EF-05 "no openssl to back-date a signature"; unm EF-05b "no openssl"; unm EF-b "no openssl"; unm EF-c "no openssl"; fi

# --- allow_symlinks and allowed_ports (X32): an EMPTY child
SYM="$E,\"security\":{\"sandbox_level\":\"elevated\"},\"capabilities\":{\"filesystem\":{\"mode\":\"read\",\"allow_symlinks\":false}}"
PRT="$E,\"security\":{\"sandbox_level\":\"elevated\"},\"capabilities\":{\"network\":{\"enabled\":true,\"https_only\":false,\"allowed_ports\":[443]}}"
SYMPROG='import "./link_mod.naab" as m\nmain {\n    print("R=" + m.hello())\n}\n'
PRTPROG='use http\nmain {\n    let r = http.get("http://naab-port-probe.invalid:8080/")\n    print("R=GOT")\n}\n'
sp() { local d="$W/$1"; mkdir -p "$d/policies"; printf "$3" > "$d/p.naab"
    printf 'export fn hello() {\n    return "SYMLINK_IMPORTED"\n}\n' > "$d/real_mod.naab"; ln -sf real_mod.naab "$d/link_mod.naab"
    if [ "$2" = flat ]; then printf '{%s}\n' "$4" > "$d/govern.json"; else printf '{%s}\n' "$4" > "$d/policies/base.json"; printf '{%s,"extends":"./policies/base.json"}\n' "$E" > "$d/govern.json"; fi; }
if [ $SYMLINK_OK = 0 ]; then unm EF-06 "no symbolic link can be made here"; else
sp s_child child "$SYMPROG" "$SYM"; run "$W/s_child"; expect EF-06 "empty child keeps allow_symlinks: false" 1 "symlink imports are blocked" R=SYMLINK_IMPORTED; fi
sp p_child child "$PRTPROG" "$PRT"; run "$W/p_child"; expect EF-07 "empty child keeps allowed_ports" 1 "denied by sandbox"
if [ $SYMLINK_OK = 0 ]; then unm EF-d1 "no symbolic link can be made here"; else
sp s_flat flat "$SYMPROG" "$SYM"; run "$W/s_flat"; expect EF-d1 "allow_symlinks: false refuses flat" 1 "symlink imports are blocked"; fi
sp p_flat flat "$PRTPROG" "$PRT"; run "$W/p_flat"; expect EF-d2 "allowed_ports refuses flat" 1 "denied by sandbox"
if [ $SYMLINK_OK = 0 ]; then unm EF-e "no symbolic link can be made here"; else
sp s_open child "$SYMPROG" "$E,\"security\":{\"sandbox_level\":\"elevated\"},\"capabilities\":{\"filesystem\":{\"mode\":\"read\"}}"; run "$W/s_open"; expect EF-e "symlink import runs without the rule" 0 R=SYMLINK_IMPORTED; fi

# --- twelve merged-but-unfloored settings (X33): flat control, then a child that touches the section
B33="$E,\"security\":{\"sandbox_level\":\"elevated\"},\"capabilities\":{\"shell\":{\"enabled\":true},\"filesystem\":{\"mode\":\"read\",\"allowed_paths\":[\".\"]},\"env_vars\":{\"allowed_read\":[\"HOME\"]}}"
PY() { printf 'main {\n    let r = <<python\n%s\n>>\n    print("R=" + r)\n}\n' "$1"; }
JS() { printf 'main {\n    let r = <<javascript\n%s\n>>\n    print("R=" + r)\n}\n' "$1"; }
CLEAN=$(PY "'[\"CLEAN_RAN\"]'")   # a JSON string, so an inherited polyglot_output "json" admits it
# x33 ID DESC PARENT_FRAGMENT CHILD_FRAGMENT PROGRAM RC FRAGMENT [FILE]
# [HASHED]: also report whether every line of FILE carries the chain (FILE_HASHED)
x33() { local id=$1 desc=$2 pf=$3 cf=$4 prog=$5 erc=$6 frag=$7 file=${8:-} hashed=${9:-}
    for k in flat child; do mkdir -p "$W/$id/$k/policies"; printf "$prog" > "$W/$id/$k/p.naab"; printf "$CLEAN" > "$W/$id/$k/c.naab"; done
    python3 - "$B33" "$pf" "$cf" "$W/$id" <<'PY' || { fail "$id" "fixture broken"; return; }
import json,sys
def deep(a,b):
    for k,v in b.items():
        a[k]=deep(a.get(k,{}),v) if isinstance(v,dict) and isinstance(a.get(k),dict) else v
    return a
base=json.loads('{'+sys.argv[1]+'}'); par=deep(base,json.loads(sys.argv[2]))
json.dump(par,open(sys.argv[4]+'/flat/govern.json','w')); json.dump(par,open(sys.argv[4]+'/child/policies/base.json','w'))
ch=deep({"version":"5.0","mode":"enforce","extends":"./policies/base.json"},json.loads(sys.argv[3]))
json.dump(ch,open(sys.argv[4]+'/child/govern.json','w'))
PY
    # the polyglot_output rule judges the block's RESULT, so its arms need the block to return one
    if [ $PY_OK = 0 ] && [ "$id" = EF-16 ]; then unm "EF-f-$id" "$desc needs a <<python>> block's value"; unm "$id" "$desc needs a <<python>> block's value"
    else
    for k in flat child; do RC=0; OUT=$(cd "$W/$id/$k" && rm -f "$file" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?
        if [ -n "$file" ]; then if [ -s "$W/$id/$k/$file" ]; then OUT="$OUT
FILE_WRITTEN"; else OUT="$OUT
FILE_ABSENT"; fi; fi
        # every line chained: with tamper evidence off a check line carries no
        # prev_hash, while a run's own anchors may (so "any line" decides nothing)
        if [ -n "$hashed" ]; then if [ -s "$W/$id/$k/$file" ] && ! grep -qvE '"prev_hash"|^$' "$W/$id/$k/$file"; then OUT="$OUT
FILE_HASHED"; else OUT="$OUT
FILE_UNHASHED"; fi; fi
        if [ $k = flat ]; then expect "EF-f-$id" "$desc refuses/records flat" "$erc" "$frag"
        else expect "$id" "a child touching the section keeps the parent's $desc" "$erc" "$frag"; fi; done
    fi
    # a prerequisite is not program-specific: once inherited it refuses every program, so its
    # no-over-refusal control (EF-g-EF-17, below) uses a prerequisite the host meets
    [ "$id" = EF-17 ] && return
    if [ $PY_OK = 0 ]; then unm "EF-g-$id" "the subject-free program is a <<python>> block's value"; return; fi
    run "$W/$id/child" c.naab; expect "EF-g-$id" "a subject-free program runs under the $desc child" 0 'R=["CLEAN_RAN"]'; }
x33 EF-08 "restrictions.imports allowlist" '{"restrictions":{"imports":{"enabled":true,"level":"hard","mode":"allowlist","allowed":{"python":["math"]}}}}' '{"restrictions":{"imports":{"enabled":true,"level":"hard"}}}' "$(PY 'import json
"IMP_" + json.dumps(1)')" 3 "Rule: restrictions.imports.allowed.python"
x33 EF-09 "per_language imports allowlist" '{"languages":{"per_language":{"python":{"imports":{"mode":"allowlist","allowed":["math"]}}}}}' '{"languages":{"per_language":{"python":{"banned_functions":["zzz_unused("]}}}}' "$(PY 'import json
"IMP_" + json.dumps(2)')" 3 "Rule: languages.per_language.python.imports.allowed"
x33 EF-10 "dangerous_calls.blocklist_extra" '{"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard","blocklist_extra":["corp_forbidden_call"]}}}' '{"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard"}}}' "$(PY 'def corp_forbidden_call():
    return "RAN_EXTRA"
corp_forbidden_call()')" 3 "Rule: restrictions.dangerous_calls.blocklist_extra"
x33 EF-11 "no_path_traversal.custom_patterns" '{"code_quality":{"no_path_traversal":{"enabled":true,"level":"hard","custom_patterns":["SECRET_VAULT_DIR"]}}}' '{"code_quality":{"no_path_traversal":{"enabled":true,"level":"hard"}}}' "$(PY 'SECRET_VAULT_DIR = "OPENED"
SECRET_VAULT_DIR')" 3 "Rule: code_quality.no_path_traversal"
x33 EF-12 "no_placeholders.custom_markers" '{"code_quality":{"no_placeholders":{"enabled":true,"level":"hard","custom_markers":["CORP_STUB_MARKER"]}}}' '{"code_quality":{"no_placeholders":{"enabled":true,"level":"hard"}}}' "$(PY 'CORP_STUB_MARKER = "RAN_STUB"
CORP_STUB_MARKER')" 3 "Rule: code_quality.no_placeholders"
x33 EF-13 "contracts.functions" '{"contracts":{"level":"hard","functions":{"compute":{"ensures":["result > 0"]}}}}' '{"contracts":{"functions":{"compute":{}}}}' 'fn compute() {\n    return -5\n}\nmain {\n    print("R=VAL" + compute())\n}\n' 3 "Rule: contracts"
x33 EF-14 "behavioral_sequences" '{"behavioral_sequences":{"enabled":true,"patterns":[{"name":"rd_env","sequence":["file.read","env.get"],"level":"hard"}]}}' '{"behavioral_sequences":{"enabled":false}}' 'use file\nuse env\nmain {\n    let a = file.read("p.naab")\n    let b = env.get("HOME")\n    print("R=BSD_RAN")\n}\n' 3 "Rule: behavioral_sequences.rd_env"
x33 EF-15 "per_language.javascript.no_var" '{"languages":{"per_language":{"javascript":{"no_var":"hard"}}}}' '{"languages":{"per_language":{"javascript":{"banned_functions":["zzz_unused("]}}}}' "$(JS 'var x = 7; "V" + x')" 3 "Rule: languages.per_language.javascript.no_var"
x33 EF-16 "restrictions.polyglot_output.format" '{"restrictions":{"polyglot_output":{"format":"json"}}}' '{"restrictions":{"polyglot_output":{"format":"any"}}}' "$(PY '"NOTJSON"')" 3 "Rule: restrictions.polyglot_output"
x33 EF-17 "prerequisites" '{"prerequisites":{"enabled":true,"checks":[{"type":"python_version","name":"python3","required":">=99.0","level":"hard"}]}}' '{"prerequisites":{"enabled":false}}' 'main {\n    print("R=PREREQ_RAN")\n}\n' 3 "Rule: prerequisite.python_version.python3"
mkdir -p "$W/pre_ok/policies"; printf "$CLEAN" > "$W/pre_ok/c.naab"
printf '{%s,"prerequisites":{"enabled":true,"checks":[{"type":"python_version","name":"python3","required":">=3.0","level":"hard"}]}}\n' "$B33" > "$W/pre_ok/policies/base.json"
printf '{"version":"5.0","mode":"enforce","extends":"./policies/base.json","prerequisites":{"enabled":false}}\n' > "$W/pre_ok/govern.json"
if [ $PY_OK = 0 ]; then unm EF-g-EF-17 "the subject-free program is a <<python>> block's value"; else
run "$W/pre_ok" c.naab; expect EF-g-EF-17 "a met prerequisite inherited by the child: the program runs" 0 'R=["CLEAN_RAN"]'; fi
x33 EF-18 "telemetry" '{"telemetry":{"enabled":true,"output_file":"tel.jsonl"}}' '{"telemetry":{"enabled":false}}' "$(PY '"T"')" 0 FILE_WRITTEN tel.jsonl
x33 EF-19 "audit" '{"audit":{"level":"full","output_file":"aud.jsonl"}}' '{"audit":{"level":"none"}}' "$(PY '"A"')" 0 FILE_WRITTEN aud.jsonl
# EF-20..EF-24 (2026-12-21): the parts of #436's fix no arm caught. EF-22's and
# EF-24's children switch tamper evidence off themselves: a child that says
# nothing has the chain anyway (the loader switches telemetry's on when an output
# file is set and the switch is not written; the merge copies the audit trail's),
# so the floor is never reached.
x33 EF-20 "contract entry level" '{"contracts":{"level":"advisory","functions":{"compute":{"level":"hard","ensures":["result > 0"]}}}}' '{"contracts":{"functions":{"compute":{"level":"advisory"}}}}' 'fn compute() {\n    return -5\n}\nmain {\n    print("R=VAL" + compute())\n}\n' 3 "Rule: contracts"
# EF-21 reads a ./proc/status the suite makes: the pattern matches the path as
# written (`*/proc/*`), and build-windows has no /proc to read.
for k in flat child; do mkdir -p "$W/EF-21/$k/proc"; printf 'probe\n' > "$W/EF-21/$k/proc/status"; done
x33 EF-21 "built-in sequence patterns" '{"behavioral_sequences":{"enabled":true}}' '{"behavioral_sequences":{"enabled":true,"patterns":[{"name":"rd_env","sequence":["file.read","env.get"],"level":"hard"}]}}' 'use file\nuse process\nmain {\n    let a = file.read("./proc/status")\n    let r = process.run("echo", ["BSD_RAN"])\n    print("R=" + r["stdout"])\n}\n' 3 "Rule: behavioral_sequences.sandbox_probe_escape"
x33 EF-22 "telemetry tamper evidence" '{"telemetry":{"enabled":true,"output_file":"tel.jsonl","tamper_evidence":{"enabled":true}}}' '{"telemetry":{"enabled":true,"output_file":"tel.jsonl","tamper_evidence":{"enabled":false}}}' "$(PY '"T"')" 0 FILE_HASHED tel.jsonl hashed
x33 EF-23 "audit file (the child's trail off)" '{"audit":{"level":"full","output_file":"aud.jsonl"}}' '{"audit":{"level":"none","output_file":"own.jsonl"}}' "$(PY '"A"')" 0 FILE_WRITTEN aud.jsonl
x33 EF-24 "audit tamper evidence" '{"audit":{"level":"full","output_file":"aud.jsonl","tamper_evidence":{"enabled":true}}}' '{"audit":{"level":"full","output_file":"aud.jsonl","tamper_evidence":{"enabled":false}}}' "$(PY '"A"')" 0 FILE_HASHED aud.jsonl hashed

echo "== test_extends_floor_gaps: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
