#!/usr/bin/env bash
# What a mid-run reload did not see, and levels read as advisory (the
# playbook's X18, X25-X27, X29, X35-X37; the owner's decisions of 2026-12-22).
#
# Asked of `naab-gov ratchet`, which gives the reload's own verdict:
#   RG-18  meta.inheritance flipped (append -> replace, parent_wins ->
#          child_wins, a new max_depth): refused; RG-18c unchanged: accepted
#   RG-29  capabilities.functions switched off from advisory by an unknown
#          level: refused; RG-29h from hard, as before; RG-29c a change between
#          levels still goes by what is refused: advisory -> detect accepted
#   RG-36  a looser security.sandbox_level: refused, in each of its three
#          spellings, and named by naab-gov diff; RG-36t a tighter one: accepted
#          with the notice that it waits for the next start; RG-36n `standard`
#          written or left out under enforce is the same level: no notice
# In a running program, an operator editing the files between two blocks:
#   RG-25  a relative parent link pointed at a stricter file is seen, as is a
#          link higher in the path; RG-25a control: the same link written as an
#          absolute path; RG-25p control: "link/../file" means the file it means
#          to the system
#   RG-26  a parent's tightened max_json_depth applies to the next parse;
#          RG-26f control: in one file; RG-26s at startup the strictest value of
#          the chain applies, whichever file sets it
#   RG-27  an edit within the second of the load is seen, in one file and in a
#          parent; RG-27c control: an unchanged file is not read as changed
#   RG-27s a parent's .sig broken alone: the reload is refused, out loud, and
#          the run goes on; RG-27r a valid new signature alone: no complaint
#   RG-36L a tighter sandbox level mid-run: the notice, and the run goes on
#   RG-37  the reason written in an edited parent is reported; RG-37o the
#          child's reason for an older edit is not; RG-37c the child's own is
# At startup, each level-only setting read by hand (X35):
#   RG-35  trust.stale_signature_level, a prerequisite, a contradiction and a
#          runtime pin at detect, approval_required and a misspelled level: the
#          run does not start; each beside advisory (it runs, warned) and hard
#
# Not covered: governance_baseline.level, parsed the same way and read by no
# check (the record says so). Windows: no shell executor there.
#
# Kill table (observed 2026-12-22: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   the three meta.inheritance lines gone from the table   18a 18b 18d
#   a parent's path stored with its links resolved         25 25d
#   `..` taken off the text of a path across a link        25p
#   JSON depth from the edited file alone; not at startup  26 | 26s
#   times cut to the second; a .sig not in the stamp       27f 27p | 27s
#   switching the function gate off accepted; or refused
#     between levels as well                               29 | 29o
#   a looser sandbox level accepted                        36a 36b 36c 36d 36e
#   a tighter one not noticed; not said on the terminal    36t 36L | 36L
#   the enforce clamp left out of the comparison           36b 36n
#   an older reason reported; a parent's reason not        37o | 37
#   the four levels parsed by hand, one at a time          35s | 35p | 35k | 35v
#   a stale signature at detect only warns                 35s-detect
# Red first (observed, master 447b4676): 32 arms fail; every control passes.
#
# Usage: test_reload_gaps.sh [naab-lang [naab-gov]]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { printf '%s/%s' "$(cd "$(dirname "$1")" && pwd)" "$(basename "$1")"; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"; GOV="$(abs "${2:-$(dirname "$NAAB")/naab-gov}")"
source "$ROOT/tests/helpers/trust_setup.sh"; isolate_trust_store
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_rg_XXXXXX"); trap 'rm -rf "$W"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -6 | sed 's/^/       -> /'; }
has() { grep -qF -- "$1" <<<"$OUT"; }
for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done
E='"version":"5.0","mode":"enforce"'

# --- the reload's verdict -----------------------------------------------------
mkdir -p "$W/r/p"; cd "$W/r" || exit 1
printf '{%s,"custom_rules":[{"name":"a","pattern":"STOP_A","level":"hard"}]}\n' "$E" > p/base.json
cfg() { printf '{%s%s}\n' "$E" "$2" > "$1.json"; }
ratchet() { RC=0; OUT=$("$GOV" ratchet "$1.json" "$2.json" --ratchet-only 2>&1) || RC=$?; }
refused()  { if [ "$RC" = 1 ] && has REFUSED && has "$3"; then pass "$1" "$2"; else fail "$1" "not refused: $2 (rc=$RC)" "$OUT"; fi; }
accepted() { if [ "$RC" = 0 ] && has ACCEPTED && { [ -z "${3:-}" ] || has "$3"; }; then pass "$1" "$2"; else fail "$1" "not accepted${3:+ with \"$3\"}: $2 (rc=$RC)" "$OUT"; fi; }

INH=',"extends":"./p/base.json","meta":{"inheritance":%s}'
cfg append "$(printf "$INH" '{"merge_arrays":"append"}')"; cfg replace "$(printf "$INH" '{"merge_arrays":"replace"}')"
cfg pwins "$(printf "$INH" '{"merge_strategy":"parent_wins"}')"; cfg cwins "$(printf "$INH" '{"merge_strategy":"child_wins"}')"
cfg deep "$(printf "$INH" '{"max_depth":4}')"; cfg deeper "$(printf "$INH" '{"max_depth":5}')"
ratchet append replace; refused RG-18a "merge_arrays append -> replace" "meta.inheritance.merge_arrays"
ratchet pwins cwins;    refused RG-18b "merge_strategy parent_wins -> child_wins" "meta.inheritance.merge_strategy"
ratchet deep deeper;    refused RG-18d "a new max_depth" "meta.inheritance.max_depth"
ratchet append append;  accepted RG-18c "the same meta.inheritance"

for l in advisory detect hard bogus; do cfg "f_$l" ",\"capabilities\":{\"functions\":{\"level\":\"$l\",\"default\":{\"allowed_actions\":[\"FS_READ\"]}}}"; done
ratchet f_advisory f_bogus;  refused RG-29 "the function gate switched off from advisory" "capabilities.functions.level: advisory -> off"
ratchet f_hard f_bogus;      refused RG-29h "the function gate switched off from hard" "capabilities.functions.level"
if [ "$(grep -cF 'capabilities.functions.level' <<<"$OUT")" = 1 ]; then pass RG-29o "and it is named once"; else fail RG-29o "one change was reported more than once" "$OUT"; fi
ratchet f_advisory f_detect; accepted RG-29c "advisory -> detect"
ratchet f_advisory f_advisory; accepted RG-29s "an unchanged advisory gate"

s_std=',"security":{"sandbox_level":"standard"}'; cfg std "$s_std"; cfg none ''
cfg elev ',"security":{"sandbox_level":"elevated"}'; cfg unr ',"security":{"sandbox_level":"unrestricted"}'; cfg restr ',"security":{"sandbox_level":"restricted"}'
cfg elev_top ',"sandbox_level":"elevated"'; cfg elev_gov ',"governance":{"sandbox_level":"elevated"}'
ratchet std unr;       refused RG-36a "standard -> unrestricted" "security.sandbox_level: standard -> unrestricted (loosened)"
ratchet none elev;     refused RG-36b "none (standard, under enforce) -> elevated" "security.sandbox_level: standard -> elevated"
ratchet std elev_top;  refused RG-36c "the top-level spelling" "security.sandbox_level: standard -> elevated"
ratchet std elev_gov;  refused RG-36d "the governance.* spelling" "security.sandbox_level: standard -> elevated"
ratchet elev restr;    accepted RG-36t "elevated -> restricted" "it applies from the next start"
ratchet std none;      if [ "$RC" = 0 ] && has ACCEPTED && ! has sandbox_level; then pass RG-36n "standard written or left out is one level"; else fail RG-36n "one level read as two (rc=$RC)" "$OUT"; fi
RC=0; OUT=$("$GOV" diff std.json unr.json 2>&1) || RC=$?
if [ "$RC" = 1 ] && has "security.sandbox_level: standard -> unrestricted"; then pass RG-36e "naab-gov diff names it"; else fail RG-36e "naab-gov diff does not name it (rc=$RC)" "$OUT"; fi

# --- the levels read by hand --------------------------------------------------
# An SQL block, because a runtime pin is judged when its language runs.
lv() { local d="$W/lv_$1_$2"; mkdir -p "$d"; printf '{%s%s}\n' "$E" "$3" > "$d/govern.json"; printf 'main {\n    let q = <<sql\nSELECT 1 AS n\n>>\n    print("R=ran")\n}\n' > "$d/p.naab"
       RC=0; OUT=$(cd "$d" && "$NAAB" p.naab 2>&1) || RC=$?; }
prq() { lv prereq "$1" ',"prerequisites":{"enabled":true,"checks":[{"type":"env","name":"RG_NOT_SET","required":"exists","level":"'"$1"'"}]}'; }
con() { lv contra "$1" ',"capabilities":{"network":{"enabled":false,"allowed_hosts":["a.example"]}},"contradiction_detection":{"enabled":true,"max_level":"'"$1"'"}'; }
pin() { lv pin "$1" ',"runtime_versions":[{"language":"sql","required":">=999","level":"'"$1"'"}]'; }
OLD=""
if command -v openssl >/dev/null 2>&1; then
    export NAAB_TRUST_STORE_DIR="$W/keys"
    "$NAAB" --keygen "$W/k.pem" >/dev/null 2>&1; "$NAAB" --trust-key "$W/k.pem.pub" >/dev/null 2>&1; isolate_trust_store
    printf x > "$W/pl"; openssl pkeyutl -sign -rawin -inkey "$W/k.pem" -in "$W/pl" >/dev/null 2>&1 && OLD=1
fi
sig() { local d="$W/lv_sig_$1" ts; mkdir -p "$d"; printf '{%s,"trust":{"max_signature_age_days":30,"stale_signature_level":"%s"}}\n' "$E" "$1" > "$d/govern.json"
        printf 'main {\n    print("R=ran")\n}\n' > "$d/p.naab"; ts=$(( $(date +%s) - 90 * 86400 ))
        { cat "$d/govern.json"; printf ':%s' "$ts"; } > "$W/pl"
        printf 'ed25519:%s:%s' "$(openssl pkeyutl -sign -rawin -inkey "$W/k.pem" -in "$W/pl" 2>/dev/null | base64 | tr -d '\n')" "$ts" > "$d/govern.json.sig"
        RC=0; OUT=$(cd "$d" && NAAB_TRUST_STORE_DIR="$W/keys" "$NAAB" p.naab 2>&1) || RC=$?; }
levels() {  # ID FN WHAT TEXT: TEXT proves the check fired
    $2 advisory; if [ "$RC" = 0 ] && has "R=ran" && has "$4"; then A=1; else A=0; AO=$OUT; fi
    $2 hard;     if [ "$RC" != 0 ] && ! has "R=ran" && has "$4"; then H=1; else H=0; AO=$OUT; fi
    if [ $A$H != 11 ]; then unm "$1" "$3: the check does not fire here as a control (advisory $A, hard $H): $(grep -v 'OS conf' <<<"$AO" | head -2 | tr '\n' ' ')"; return; fi
    pass "$1c" "CONTROL $3: advisory warns, hard refuses"
    for l in detect approval_required hardd; do $2 $l
        if [ "$RC" != 0 ] && ! has "R=ran" && has "$4"; then pass "$1-$l" "$3 at $l: the run does not start (rc=$RC)"
        else fail "$1-$l" "$3 at $l ran as advisory (rc=$RC)" "$OUT"; fi; done; }
levels RG-35p prq "a failed prerequisite" "RG_NOT_SET"
levels RG-35k con "a contradiction" "CONTRA-002"
levels RG-35v pin "a runtime pin" ">=999"
if [ -n "$OLD" ]; then levels RG-35s sig "a stale signature" "days old"; else unm RG-35s "no openssl that signs Ed25519"; fi

# --- in a running program -----------------------------------------------------
# The program asks for the edit and waits for it; an operator outside it makes it.
printf 'use json\nmain {\n    let a = <<sh\ntouch q/go; i=0; while [ ! -f q/done ] && [ $i -lt 200 ]; do sleep 0.05; i=$((i+1)); done; [ -f q/done ] && echo EDITED\n>>\n    print("A=" + a)\n    let t = <<sh\necho tick\n>>\n    print("P=" + string(json.parse("[[[[[[1]]]]]]")))\n    let r = <<sh\necho stop_here\n>>\n    print("R=" + r)\n}\n' > "$W/live.naab"
# Past the whole second before the edit, so that only the RG-27f/p arms, which
# set the times themselves, depend on finer ones.
live() {  # live DIR EDIT -> RC, OUT; EDIT runs in DIR once the first block is running
    local d="$W/$1" op; mkdir -p "$d/q"; cp "$W/live.naab" "$d/p.naab"
    ( cd "$d" && for i in $(seq 400); do [ -f q/go ] && break; sleep 0.05; done; sleep 1.1; eval "$2"; touch q/done ) & op=$!
    RC=0; OUT=$(cd "$d" && "$NAAB" p.naab 2>&1) || RC=$?
    kill $op 2>/dev/null; wait $op 2>/dev/null; }
SH='"security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true}}'
ban() { printf '{%s,%s,"languages":{"per_language":{"shell":{"banned_commands":[%s]}}}%s}\n' "$E" "$SH" "$1" "${2:-}"; }
LOOSE=$(ban '"echo other"'); TIGHT=$(ban '"echo other","echo stop_here"')
proj() { mkdir -p "$W/$1/p"; printf '%s\n' "$LOOSE" > "$W/$1/p/loose.json"; printf '%s\n' "$TIGHT" > "$W/$1/p/tight.json"; touch -d '-100 seconds' "$W/$1/p/loose.json"
         [ -n "${2:-}" ] && printf '{%s,"extends":"%s"}\n' "$E" "$2" > "$W/$1/govern.json"; return 0; }
stopped() { if [ "$RC" = 3 ] && has "A=EDITED" && has "banned_commands" && ! has "R=stop_here"; then pass "$1" "$2"
            else fail "$1" "not applied to the next block: $2 (rc=$RC)" "$OUT"; fi; }
quiet() { if [ "$RC" = 0 ] && has "A=EDITED" && has "R=stop_here" && ! has "reload" && ! has "Reload"; then pass "$1" "$2"
          else fail "$1" "read as a change: $2 (rc=$RC)" "$OUT"; fi; }

proj c0 ./p/loose.json; live c0 true
if ! has "A=EDITED"; then unm RG-live "no shell block runs here: $(head -2 <<<"$OUT" | tr '\n' ' ')"
    echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; [ "$FAIL" = 0 ]; exit; fi
quiet RG-27c "an unchanged chain is not read as changed"

proj x25 ./p/cur.json; ln -s loose.json "$W/x25/p/cur.json"
live x25 'ln -sfn tight.json p/cur.json'; stopped RG-25 "a relative parent link pointed at a stricter file"
proj x25d ./cur/base.json; mkdir "$W/x25d/v1" "$W/x25d/v2"; mv "$W/x25d/p/loose.json" "$W/x25d/v1/base.json"; mv "$W/x25d/p/tight.json" "$W/x25d/v2/base.json"; ln -s v1 "$W/x25d/cur"
live x25d 'ln -sfn v2 cur'; stopped RG-25d "a link higher in the parent's path"
proj x25a "$W/x25a/p/cur.json"; ln -s loose.json "$W/x25a/p/cur.json"
live x25a 'ln -sfn tight.json p/cur.json'; stopped RG-25a "CONTROL the same link written as an absolute path"
proj x25p ./away/../base.json; mkdir -p "$W/x25p/far/in"; ln -s far/in "$W/x25p/away"; printf '%s\n' "$TIGHT" > "$W/x25p/far/base.json"; printf '%s\n' "$LOOSE" > "$W/x25p/base.json"
live x25p true; stopped RG-25p 'CONTROL "link/../file" is read as the system reads it'

depth() { printf '{%s,%s,"limits":{"data":{"max_json_depth":%s}}}\n' "$E" "$SH" "$1"; }
deepjson() { if [ "$RC" != 0 ] && has "A=EDITED" && has "depth" && ! has "P="; then pass "$1" "$2"; else fail "$1" "not applied: $2 (rc=$RC)" "$OUT"; fi; }
proj x26 ./p/base.json; depth 64 > "$W/x26/p/base.json"; D2=$(depth 2)
live x26 "printf '%s\n' '$D2' > p/base.json"; deepjson RG-26 "a parent's max_json_depth tightened mid-run"
mkdir -p "$W/x26f"; depth 64 > "$W/x26f/govern.json"
live x26f "printf '%s\n' '$D2' > govern.json"; deepjson RG-26f "CONTROL the same edit in one file"
start() { mkdir -p "$W/$1/p"; depth "$3" > "$W/$1/p/base.json"; printf '{%s,"extends":"./p/base.json","limits":{"data":{"max_json_depth":%s}}}\n' "$E" "$2" > "$W/$1/govern.json"; live "$1" true; }
start x26s 2 64; deepjson RG-26s "at startup, a child stricter than its parent"
start x26t 64 2; deepjson RG-26t "at startup, a parent stricter than its child"
start x26u 64 32; if [ "$RC" = 0 ] && has "P=[[[[[[1]]]]]]"; then pass RG-26u "CONTROL a depth both allow parses"; else fail RG-26u "a depth both allow was refused (rc=$RC)" "$OUT"; fi

T0=$(( $(date +%s) - 5 )); mkdir -p "$W/x27f"; printf '%s\n' "$LOOSE" > "$W/x27f/govern.json"; printf '%s\n' "$TIGHT" > "$W/x27f/next.json"; touch -d "@$T0.1" "$W/x27f/govern.json"
if [ "$(stat -c %y "$W/x27f/govern.json" 2>/dev/null | sed 's/.*\.\([0-9]\).*/\1/')" != 1 ]; then unm RG-27f "this filesystem keeps whole seconds only"
else
    live x27f "cp next.json govern.json; touch -d @$T0.9 govern.json"; stopped RG-27f "an edit within the second of the load, in one file"
    proj x27p ./p/base.json; cp "$W/x27p/p/loose.json" "$W/x27p/p/base.json"; touch -d "@$T0.1" "$W/x27p/p/base.json"
    live x27p "cp p/tight.json p/base.json; touch -d @$T0.9 p/base.json"; stopped RG-27p "an edit within the second of the load, in a parent"
fi
export NAAB_TRUST_STORE_DIR="$W/skeys"; "$NAAB" --keygen "$W/s.pem" >/dev/null 2>&1; "$NAAB" --trust-key "$W/s.pem.pub" >/dev/null 2>&1
signed() { proj "$1" ./p/base.json; cp "$W/$1/p/loose.json" "$W/$1/p/base.json"
           for f in govern.json p/base.json; do NAAB_SIGNING_KEY="$W/s.pem" "$NAAB" --sign-governance "$W/$1/$f" >/dev/null 2>&1; done; }
signed x27s; live x27s 'echo "ed25519:AAAA:1" > p/base.json.sig'
if [ "$RC" = 0 ] && has "A=EDITED" && has "R=stop_here" && has "Reload rejected"; then pass RG-27s "a parent's signature broken alone is reported, and the run goes on"
else fail RG-27s "a parent's signature was broken and nothing said so (rc=$RC)" "$OUT"; fi
signed x27r; live x27r "NAAB_SIGNING_KEY='$W/s.pem' '$NAAB' --sign-governance p/base.json >/dev/null 2>&1"
if [ "$RC" = 0 ] && has "A=EDITED" && has "R=stop_here" && ! has "rejected"; then pass RG-27r "a valid new signature alone draws no complaint"
else fail RG-27r "a valid new signature was refused (rc=$RC)" "$OUT"; fi
isolate_trust_store

proj x36; printf '%s\n' "$LOOSE" > "$W/x36/govern.json"; STD=${LOOSE/elevated/standard}
live x36 "printf '%s\n' '$STD' > govern.json"
if [ "$RC" = 0 ] && has "A=EDITED" && has "R=stop_here" && has "applies from the next start"; then pass RG-36L "a tighter level mid-run says it waits for the next start"
else fail RG-36L "a tighter level was accepted without saying it does not apply (rc=$RC)" "$OUT"; fi

why() { printf '{%s,%s,"update_reason":"%s","languages":{"per_language":{"shell":{"banned_commands":["echo other","echo late"]}}}}\n' "$E" "$SH" "$1"; }
WP=$(why PARENT_WHY); proj x37 ./p/base.json; cp "$W/x37/p/loose.json" "$W/x37/p/base.json"
live x37 "printf '%s\n' '$WP' > p/base.json"
if has "A=EDITED" && has "Config reloaded" && has "PARENT_WHY"; then pass RG-37 "the reason written in an edited parent is reported"; else fail RG-37 "a parent's reason was not reported" "$OUT"; fi
proj x37o ./p/base.json; cp "$W/x37o/p/loose.json" "$W/x37o/p/base.json"; printf '{%s,"extends":"./p/base.json","update_reason":"OLD_WHY"}\n' "$E" > "$W/x37o/govern.json"
live x37o 'cp p/tight.json p/base.json'
if has "A=EDITED" && has "Config reloaded" && ! has "OLD_WHY"; then pass RG-37o "the child's reason for an older edit is not given for this one"; else fail RG-37o "a parent's edit was reported with the child's old reason" "$OUT"; fi
proj x37c ./p/loose.json; live x37c "printf '%s\n' '{$E,\"extends\":\"./p/loose.json\",\"update_reason\":\"CHILD_WHY\"}' > govern.json"
if has "A=EDITED" && has "Config reloaded" && has "CHILD_WHY"; then pass RG-37c "CONTROL the child's own reason is reported"; else fail RG-37c "the child's own reason was not reported" "$OUT"; fi

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
