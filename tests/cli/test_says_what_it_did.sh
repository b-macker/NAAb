#!/usr/bin/env bash
# What NAAb's own reports claim about themselves (the playbook's X1-X3, X5-X8,
# X10; the owner's decisions of 2026-12-22). Each was a report that said more,
# or less, than was true: a version naming no build, a lint that kept a config
# typo to itself, a verifier that passed an empty file.
#
#   SW-01  naab-lang version names a commit and a build time, not "dev" (X1)
#   SW-01b in a git checkout, the commit is this one
#   SW-02  naab-gov ratchet's help says where <new>'s parents are read (X2);
#          SW-02b the rule itself: a parent loosened beside <new> is refused
#   SW-03  lint prints the unknown-key warning a run prints (X3); SW-03c none
#          for a clean config
#   SW-04  a misspelled setting in an `extends` parent, and in that parent's own
#          parent, is named with its file, by a run and by lint (A340); SW-04c
#          controls: the child's own names no parent, and a clean chain draws
#          nothing
#   SW-05  --verify-telemetry-chain: an empty file and a chainless one exit 2
#          (X5); SW-05c control: a real chain exits 0
#   SW-05a naab-verify-audit on an empty trail: NOT VERIFIABLE, exit 3
#   SW-06  a misspelled key is never corrected to a retired one (X6); SW-06c
#          control: it is still corrected to a live one, and the retired key
#          itself loads quietly
#   SW-07  a child setting its extends parent overrides is named (X7); SW-07c
#          an inherited setting the child never wrote is not, nor (SW-07e) one
#          the merge does not carry and the floor does; SW-07d a child as
#          strict as its parent draws no note
#   SW-08  lint accepts an import path with "../" in all three forms (X8);
#          SW-08b "../" in a string, SW-08c in a block's JavaScript import and
#          SW-08d on an import's own line are still refused
#   SW-10  an unkeyed chain verifies and says it is unkeyed (X10); SW-10b a run
#          warns when only the verifier's variable is set; SW-10c/d controls: a
#          keyed chain, and a run without the variable, say nothing
#
# Kill table (observed 2026-12-22: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   Git: a fixed word                                      01
#   the chain verifier exits 0 on nothing; the audit one   05-empty 05-plain | 05a
#   a retired key offered as a correction                  06
#   overridden settings not named; an unwritten one named  07 | 07e
#   import paths judged; every string exempted             08-1 08-2 08-3 | 08b
#   the unkeyed chain, and the variable, not mentioned     10 | 10b
#   parents not checked; only the nearest; not named (2026-12-23)  04-run 04-lint
# Red first (observed, master 447b4676): 13 arms fail; every control passes.
# SW-04, added later: red on 3e6b4dfa.
#
# Usage: test_says_what_it_did.sh [naab-lang [naab-gov [naab-verify-audit]]]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { printf '%s/%s' "$(cd "$(dirname "$1")" && pwd)" "$(basename "$1")"; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"; GOV="$(abs "${2:-$ROOT/build/naab-gov}")"
AUDIT="$(abs "${3:-$ROOT/build/naab-verify-audit}")"
source "$ROOT/tests/helpers/trust_setup.sh"; isolate_trust_store
unset NAAB_TELEMETRY_HMAC_KEY
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_sw_XXXXXX"); trap 'rm -rf "$W"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && head -5 <<<"$3" | sed 's/^/       -> /'; }
has() { grep -qF -- "$1" <<<"$OUT"; }
# ok ID DESC RC  then conditions as a command list evaluated by the caller
cap() { RC=0; OUT=$("$@" 2>&1) || RC=$?; OUT=${OUT//$'\r'/}; }   # a native Windows build ends lines in CRLF
for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done

E='"version":"5.0","mode":"enforce"'
printf 'main {\n    print("R=ran")\n}\n' > "$W/p.naab"

# --- X1 ---
cap "$NAAB" version
if [ "$RC" = 0 ] && grep -qE '^Git: ([0-9a-f]{12}(-dirty)?|unknown)$' <<<"$OUT" &&
   grep -qE '^Built: 20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9:]{8} UTC$' <<<"$OUT"; then pass SW-01 "version names a commit and a build time"
else fail SW-01 "version does not name its build (rc=$RC)" "$OUT"; fi
HEAD12=$(git -C "$ROOT" rev-parse --short=12 HEAD 2>/dev/null || true)
if [ -z "$HEAD12" ] || ! grep -qE '^Git: [0-9a-f]{12}' <<<"$OUT"; then unm SW-01b "no git checkout to compare with, or a build made without git"
elif [ -z "$(git -C "$ROOT" log -1 --format=%H --diff-filter=ACMRD "$(sed -n 's/^Git: \([0-9a-f]*\).*/\1/p' <<<"$OUT")" -- 2>/dev/null)" ]; then fail SW-01b "the commit it names is not in this repository" "$OUT"
else pass SW-01b "the commit it names is in this repository"; fi

# --- X2 ---
cap "$GOV" --help
if has 'parents are read beside <new>'; then pass SW-02 "ratchet's help says where <new>'s parents are read"
else fail SW-02 "ratchet's help does not say where <new>'s parents are read" "$(grep -A4 'judged as if' <<<"$OUT")"; fi
mkdir -p "$W/a/p" "$W/b/p"
for d in a b; do printf '{%s,"extends":"./p/base.json"}\n' "$E" > "$W/$d/g.json"; done
printf '{%s,"capabilities":{"shell":{"enabled":false}}}\n' "$E" > "$W/a/p/base.json"
printf '{%s,"capabilities":{"shell":{"enabled":true}}}\n' "$E" > "$W/b/p/base.json"
cap "$GOV" ratchet "$W/a/g.json" "$W/b/g.json" --ratchet-only
if [ "$RC" = 1 ] && has "capabilities.shell.enabled"; then pass SW-02b "a parent loosened beside <new> is refused"
else fail SW-02b "a parent loosened beside <new> was not refused (rc=$RC)" "$OUT"; fi

# --- X3 ---
mkdir -p "$W/x3" "$W/x3c"; cp "$W/p.naab" "$W/x3/"; cp "$W/p.naab" "$W/x3c/"
printf '{%s,"capabilities":{"filesytem":{"mode":"none"}}}\n' "$E" > "$W/x3/govern.json"
printf '{%s,"capabilities":{"filesystem":{"mode":"none"}}}\n' "$E" > "$W/x3c/govern.json"
KEYWARN='"capabilities.filesytem" is not a setting'
OUT=$(cd "$W/x3" && "$NAAB" p.naab 2>&1); RUNW=0; has "$KEYWARN" && RUNW=1
OUT=$(cd "$W/x3" && "$GOV" lint p.naab 2>&1)
if [ $RUNW = 1 ] && has "$KEYWARN"; then pass SW-03 "lint names a misspelled setting, as a run does"
else fail SW-03 "lint kept a misspelled setting to itself (a run warned: $RUNW)" "$OUT"; fi
OUT=$(cd "$W/x3c" && "$GOV" lint p.naab 2>&1)
if ! has "is not a setting" && ! has "Unknown key"; then pass SW-03c "a clean config draws no warning"
else fail SW-03c "a clean config drew a warning" "$OUT"; fi

# --- A340: the parents of an extends chain ---
KEYPAR='"capabilities.filesytem" is not a setting the engine reads'
KEYGP='Unknown key "telemetri"'
chain() { # DIR CHILD-EXTRA BASE-EXTRA GRAND-EXTRA
    mkdir -p "$1"; cp "$W/p.naab" "$1/"
    printf '{%s,"extends":"./base.json"%s}\n' "$E" "$2" > "$1/govern.json"
    printf '{%s,"extends":"./grand.json"%s}\n' "$E" "$3" > "$1/base.json"
    printf '{%s%s}\n' "$E" "$4" > "$1/grand.json"; }
chain "$W/x4" "" ',"capabilities":{"filesytem":{"mode":"none"}}' ',"telemetri":{"enabled":true}'
for who in run lint; do
    if [ $who = run ]; then OUT=$(cd "$W/x4" && "$NAAB" p.naab 2>&1); else OUT=$(cd "$W/x4" && "$GOV" lint p.naab 2>&1); fi
    if [ "$(grep -F -- "$KEYPAR" <<<"$OUT" | grep -cF "(in the extends parent base.json)")" = 1 ] &&
       [ "$(grep -F -- "$KEYGP" <<<"$OUT" | grep -cF "(in the extends parent grand.json)")" = 1 ]; then
        pass "SW-04-$who" "a misspelled setting in a parent and in a grandparent is named, each with its file ($who)"
    else fail "SW-04-$who" "a misspelled setting in an extends parent was kept quiet ($who)" "$OUT"; fi
done
chain "$W/x4c" ',"capabilities":{"filesytem":{"mode":"none"}}' "" ""
OUT=$(cd "$W/x4c" && "$NAAB" p.naab 2>&1); own=1
{ has "$KEYPAR" && ! has "(in the extends parent"; } || own=0
chain "$W/x4d" "" "" ""
OUT2=$OUT; OUT=$(cd "$W/x4d" && "$NAAB" p.naab 2>&1)
if [ $own = 1 ] && has "R=ran" && ! has "is not a setting" && ! has "Unknown key"; then pass SW-04c "the child's own is not put on a parent, and a clean chain draws nothing"
else fail SW-04c "a warning named the wrong file, or a clean chain drew one (own=$own)" "$OUT2
$OUT"; fi

# --- X5, X10 ---
mkdir -p "$W/t"; cp "$W/p.naab" "$W/t/"; : > "$W/t/empty.jsonl"; printf '{"event":"x"}\n' > "$W/t/plain.jsonl"
TC='"telemetry":{"enabled":true,"output_file":"t.jsonl","tamper_evidence":{"enabled":true%s}}'
printf "{%s,$TC}\n" "$E" "" > "$W/t/govern.json"
(cd "$W/t" && "$NAAB" p.naab >/dev/null 2>&1)
for f in empty plain; do cap "$NAAB" --verify-telemetry-chain "$W/t/$f.jsonl"
    if [ "$RC" = 2 ] && has "NOT VERIFIED"; then pass "SW-05-$f" "a file with no chained event is not verified, exit 2"
    else fail "SW-05-$f" "a file with no chained event read as verified (rc=$RC)" "$OUT"; fi; done
cap "$NAAB" --verify-telemetry-chain "$W/t/t.jsonl"
if [ "$RC" = 0 ] && has "Chain verified"; then pass SW-05c "a real chain verifies, exit 0"
else fail SW-05c "a real chain did not verify (rc=$RC)" "$OUT"; fi
if [ "$RC" = 0 ] && has "Unkeyed chain"; then pass SW-10 "an unkeyed chain says it is unkeyed"
else fail SW-10 "an unkeyed chain verified without saying so (rc=$RC)" "$OUT"; fi
if [ -x "$AUDIT" ]; then cap "$AUDIT" "$W/t/empty.jsonl"
    if [ "$RC" = 3 ] && has "NOT VERIFIABLE"; then pass SW-05a "an empty audit trail is NOT VERIFIABLE, exit 3"
    else fail SW-05a "an empty audit trail read as verified (rc=$RC)" "$OUT"; fi
else unm SW-05a "naab-verify-audit is not built"; fi
OUT=$(cd "$W/t" && NAAB_TELEMETRY_HMAC_KEY=k1 "$NAAB" p.naab 2>&1)
if has "written unkeyed" && has "R=ran" && ! has "k1"; then pass SW-10b "a run warns that only the verifier reads the variable"
else fail SW-10b "the variable was set, the chain unkeyed, and the run said nothing" "$OUT"; fi
OUT=$(cd "$W/t" && "$NAAB" p.naab 2>&1)
if has "R=ran" && ! has "written unkeyed"; then pass SW-10d "without the variable the run is quiet"
else fail SW-10d "an ordinary unkeyed run warned" "$OUT"; fi
mkdir -p "$W/k"; cp "$W/p.naab" "$W/k/"; printf "{%s,$TC}\n" "$E" ',"hmac_key_env":"SW_KEY"' > "$W/k/govern.json"
OUT=$(cd "$W/k" && SW_KEY=k2 NAAB_TELEMETRY_HMAC_KEY=k2 "$NAAB" p.naab 2>&1); K=0; { has "R=ran" && ! has "written unkeyed"; } && K=1
cap "$NAAB" --verify-telemetry-chain "$W/k/t.jsonl" --hmac-key k2
if [ $K = 1 ] && [ "$RC" = 0 ] && has "Chain verified" && ! has "Unkeyed"; then pass SW-10c "a keyed chain is not called unkeyed"
else fail SW-10c "a keyed chain was called unkeyed, or did not verify (rc=$RC, quiet run: $K)" "$OUT"; fi

# --- X6 ---
mkdir -p "$W/x6"; cp "$W/p.naab" "$W/x6/"
x6() { printf '{%s,"taint_tracking":{"enabled":true,"%s":%s}}\n' "$E" "$1" "$2" > "$W/x6/govern.json"; OUT=$(cd "$W/x6" && "$NAAB" p.naab 2>&1); }
x6 propagatoin '{"string_concat":true}'
if has '"taint_tracking.propagatoin" is not a setting' && ! has 'Did you mean "propagation"'; then pass SW-06 "a retired key is not offered as a correction"
else fail SW-06 "a misspelled key was corrected to one nothing reads" "$OUT"; fi
x6 sourcse '["env.get"]'
if has 'Did you mean "sources"'; then pass SW-06c "a live key is still offered"
else fail SW-06c "a live key is no longer offered" "$OUT"; fi
x6 propagation '{"string_concat":true}'
if has "R=ran" && ! has "is not a setting"; then pass SW-06d "the retired key itself loads quietly"
else fail SW-06d "the retired key drew a warning" "$OUT"; fi

# --- X7 ---
x7() { mkdir -p "$W/$1/p"; cp "$W/p.naab" "$W/$1/"; printf '{%s%s}\n' "$E" "$2" > "$W/$1/p/base.json"
       printf '{%s,"extends":"./p/base.json"%s}\n' "$E" "$3" > "$W/$1/govern.json"; OUT=$(cd "$W/$1" && "$NAAB" p.naab 2>&1); }
NOTE='is stricter than this config on'
x7 x7a ',"capabilities":{"shell":{"enabled":false},"network":{"enabled":false}}' ',"capabilities":{"shell":{"enabled":true}}'
if has "$NOTE capabilities.shell.enabled;" && has "R=ran"; then pass SW-07 "an overridden child setting is named, and only it"
else fail SW-07 "a child setting its parent overrides was dropped in silence" "$OUT"; fi
x7 x7b ',"capabilities":{"shell":{"enabled":false}}' ''
if has "R=ran" && ! has "$NOTE"; then pass SW-07c "an inherited setting draws no note"
else fail SW-07c "an inherited setting was reported as overridden" "$OUT"; fi
x7 x7e ',"capabilities":{"filesystem":{"allow_symlinks":false}}' ''
if has "R=ran" && ! has "$NOTE"; then pass SW-07e "nor one the merge leaves to the floor"
else fail SW-07e "an inherited setting was reported as overridden" "$OUT"; fi
x7 x7d ',"capabilities":{"shell":{"enabled":false}}' ',"capabilities":{"shell":{"enabled":false}},"limits":{"execution":{"loop_iterations":50}}'
if has "R=ran" && ! has "$NOTE"; then pass SW-07d "a child as strict as its parent draws no note"
else fail SW-07d "a child as strict as its parent drew a note" "$OUT"; fi

# --- X8 ---
mkdir -p "$W/x8/src" "$W/x8/lib"; printf 'export fn a() {\n    return 1\n}\n' > "$W/x8/lib/l.naab"
printf '{%s,"capabilities":{"filesystem":{"mode":"read"}},"code_quality":{"no_path_traversal":{"level":"hard"}}}\n' "$E" > "$W/x8/govern.json"
x8() { printf "$2" > "$W/x8/src/m.naab"; RC=0; OUT=$(cd "$W/x8" && "$GOV" lint src/m.naab 2>&1) || RC=$?; }
i=0
for imp in 'import "../lib/l.naab" as l' 'import * as l from "../lib/l.naab"' 'import {a} from "../lib/l.naab"'; do i=$((i+1))
    x8 a "$imp"'\nmain {\n    print("R=ran")\n}\n'; LRC=$RC; LOUT=$OUT
    OUT=$(cd "$W/x8" && "$NAAB" src/m.naab 2>&1)
    if [ $LRC = 0 ] && has "R=ran"; then pass "SW-08-$i" "lint accepts the import the run accepts"
    else fail "SW-08-$i" "lint and the run disagree about an import (lint rc=$LRC)" "$LOUT"; fi; done
trav() { if [ "$RC" = 3 ] && has "no_path_traversal"; then pass "$1" "$2"; else fail "$1" "not refused: $2 (rc=$RC)" "$OUT"; fi; }
x8 b 'main {\n    let p = "../secret"\n    print(p)\n}\n'; trav SW-08b '"../" in a string'
x8 c 'main {\n    let r = <<javascript\nimport x from "../secret"\n>>\n    print(r)\n}\n'; trav SW-08c "a polyglot block's import"
x8 d 'import "../lib/l.naab" as l\nmain {\n    print("import \\\\"../secret\\\\"")\n}\n'; trav SW-08d 'the words of an import inside a string'

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
