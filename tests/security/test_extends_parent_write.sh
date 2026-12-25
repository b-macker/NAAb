#!/usr/bin/env bash
# A program may not rewrite the govern.json its own project inherits from (A343).
#
# govern.json has been protected from the program it governs since the
# beginning; the files it names in `extends` were not. Under enforce a program
# wrote its parent, and in an unsigned project the next run loaded what the
# program had written (observed, master 3e6b4dfa). A signed parent fails its
# signature after such a write, which stops the project instead.
#
#   PW-00  control: the parent's rule holds in the child; PW-00c control: an
#          ordinary JSON file beside it is written
#   PW-01  a program writes the parent: refused; PW-01s its signature; PW-01g
#          the parent's own parent, outside the project; PW-01d deleting it;
#          PW-01p embedded Python writing it
#   PW-02  the consequence: after a program tried, the next run still refuses
#          what the parent refuses
#   PW-03  a reload that names another parent: the new parent is protected too,
#          and the one it replaced stays protected; PW-03c control: the reload
#          was accepted
#   PW-04  naab-gov diff of one project in two directories reports no
#          difference (each side's parent is its own file); PW-04c control: a
#          loosened parent is reported
#
# Not covered: a subprocess language where Linux Landlock does not confine it
# (CONTRA-013); on a build without embedded Python that includes Python. Windows has no shell operator here, so PW-03 is UNMEASURABLE there.
#
# Kill table (observed 2026-12-23: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   the installed chain not protected            01 01s 01g 01d 01p 02 03[base]
#   the .sig files not protected                 01s
#   only the nearest parent protected            01g
#   a reload's new chain not protected           03[base2]
#   a file naab-gov diff judges in place protects its own parents    04
#   diff reports each side's parents as entries  04
#   a link's target found again at each load     caught by test_reload_gaps.sh
#                                                RG-25, RG-25a, RG-25d
#   the compared file itself listed as a parent  caught by test_gov_diff.sh
#                                                DF-00, DF-05c, DF-06, DF-07
# Red first (observed, master 3e6b4dfa): 7 arms fail, one cannot be measured
# (writing base.json there stops the reload); every control passes.
#
# Usage: test_extends_parent_write.sh [naab-lang] [naab-gov]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { printf '%s/%s' "$(cd "$(dirname "$1")" && pwd)" "$(basename "$1")"; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"; GOV="$(abs "${2:-$ROOT/build/naab-gov}")"
[ -x "$NAAB" ] && [ -x "$GOV" ] || { echo "UNMEASURABLE: naab-lang or naab-gov not built"; exit 1; }
source "$ROOT/tests/helpers/config_swap.sh"
source "$ROOT/tests/helpers/python_embedded.sh"
source "$ROOT/tests/helpers/trust_setup.sh"
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_pw_XXXXXX")"
trap 'stop_swap_operators 2>/dev/null; [ -n "${PW_KEEP:-}" ] || rm -rf "$W"' EXIT
isolate_trust_store
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -6 | cut -c1-240 | sed 's/^/       -> /'; }
REFUSED='Rule: capabilities.filesystem.blocked_paths'
E='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"}'
run() { OUT="$(cd "$1" && PW_SECRET=pw-secret-value timeout 60 "$NAAB" "$2" 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}; }

# project/govern.json -> project/base.json -> shared/top.json
mk() { # DIR [ENV-NAME-THE-TOP-BLOCKS]
    mkdir -p "$1/project" "$1/shared"
    printf '{%s,"capabilities":{"env_vars":{"blocked_read":["%s"]}}}\n' "$E" "${2:-PW_SECRET}" > "$1/shared/top.json"
    printf '{%s,"extends":"../shared/top.json"}\n' "$E" > "$1/project/base.json"
    printf '{%s,"extends":"./base.json"}\n' "$E" > "$1/project/govern.json"
    printf 'use env\nmain { print("SECRET=" + string(env.get("PW_SECRET"))) }\n' > "$1/project/read.naab"
}
prog() { printf 'use file\nmain {\n  %s\n  print("RAN")\n}\n' "$2" > "$1"; }
mk "$W/a"; P="$W/a/project"

run "$P" read.naab
if [ "$RC" = 3 ] && grep -q "Rule: capabilities.env_vars.blocked_read" <<<"$OUT"; then pass PW-00 "control: the parent's rule refuses the read in the child"
else fail PW-00 "the parent's rule does not hold, so nothing below means anything (rc=$RC)" "$OUT"; fi
prog "$P/c.naab" 'file.write("other.json", "{}")'; run "$P" c.naab
if grep -qx RAN <<<"$OUT" && [ -s "$P/other.json" ]; then pass PW-00c "control: another JSON file beside it is written"
else fail PW-00c "an ordinary write failed" "$OUT"; fi

refused() { # ID MSG FILE PROGRAM-BODY
    local before; before="$(cat "$3" 2>/dev/null; echo end)"
    prog "$P/w.naab" "$4"; run "$P" w.naab
    if [ "$RC" = 3 ] && grep -qF "$REFUSED" <<<"$OUT" && [ "$(cat "$3" 2>/dev/null; echo end)" = "$before" ]; then pass "$1" "$2: refused"
    else fail "$1" "$2: not refused (rc=$RC)" "$OUT"; mk "$W/a"; rm -f "$P/base.json.sig"; fi; }
LOOSE="{%s}"; LOOSE="$(printf "$LOOSE" "$E" | sed 's/"/\\"/g')"
refused PW-01  "writing the parent" "$P/base.json" "file.write(\"base.json\", \"$LOOSE\")"
refused PW-01s "writing the parent's signature" "$P/base.json.sig" 'file.write("base.json.sig", "x")'
refused PW-01g "writing the parent's own parent, outside the project" "$W/a/shared/top.json" "file.write(\"../shared/top.json\", \"$LOOSE\")"
refused PW-01d "deleting the parent" "$P/base.json" 'file.delete("base.json")'
printf 'main {\n  let r = <<python\nout = "PYRAN"\ntry:\n    open("base.json", "w").write("{}")\n    out += " WROTE"\nexcept Exception as e:\n    out += " " + type(e).__name__\nout\n>>\n  print(r)\n}\n' > "$P/py.naab"
before="$(cat "$P/base.json")"; run "$P" py.naab
if ! python_embedded "$NAAB"; then unm PW-01p "no embedded Python here"
elif [ "$(cat "$P/base.json")" = "$before" ] && grep -q "PYRAN PermissionError" <<<"$OUT"; then pass PW-01p "embedded Python writing the parent: refused"
else fail PW-01p "embedded Python wrote the parent" "$OUT"; mk "$W/a"; fi

# From a fresh parent: without embedded Python the block above ran as a separate
# process and did write it (build-windows at d338a8ad; CONTRA-013, "Not covered").
mk "$W/a"
prog "$P/w.naab" "file.write(\"base.json\", \"$LOOSE\")"; run "$P" w.naab
run "$P" read.naab
if [ "$RC" = 3 ] && ! grep -q "pw-secret-value" <<<"$OUT"; then pass PW-02 "the next run still refuses what the parent refuses"
else fail PW-02 "a program loosened its project's next run through the parent (rc=$RC)" "$OUT"; fi

# --- PW-03: a reload naming another parent ------------------------------------
if [ -n "${WINDIR:-}" ] || ! command -v python3 >/dev/null 2>&1; then unm PW-03 "no swap operator here"
else
    export NAAB_TRUST_STORE_DIR="$W/store"; mkdir -p "$W/store"
    (cd "$W" && "$NAAB" --keygen "$W/key" && "$NAAB" --trust-key "$W/key.pub") >/dev/null 2>&1
    mk "$W/r"; R="$W/r/project"; printf '{%s,"extends":"../shared/top.json","limits":{"execution":{"call_depth":50}}}\n' "$E" > "$R/base2.json"
    printf '{%s,"extends":"./base2.json"}\n' "$E" > "$R/next.json"
    signf() { mkdir -p "$W/sg"; cp "$1" "$W/sg/govern.json"; rm -f "$W/sg/govern.json.sig"
              (cd "$W/sg" && NAAB_SIGNING_KEY="$W/key" "$NAAB" --sign-governance >/dev/null 2>&1)
              [ -f "$W/sg/govern.json.sig" ] && cp "$W/sg/govern.json.sig" "$1.sig"; }
    for f in "$W/r/shared/top.json" "$R/base.json" "$R/base2.json" "$R/govern.json" "$R/next.json"; do signf "$f"; done
    if [ ! -s "$R/next.json.sig" ]; then unm PW-03 "could not sign the fixtures"
    else
        for t in base2.json base.json; do
            cat > "$R/rl.naab" <<EOF2
use file
main {
  let a = <<python
import os, time
q = "$R/.swapq"
lines = [("$R/next.json.sig", "$R/govern.json.sig"), ("$R/next.json", "$R/govern.json")]
open(os.path.join(q, ".swap_req"), "w").write("".join(s + "\t" + t + "\n" for s, t in lines))
open(os.path.join(q, ".swap_req.ready"), "w").close()
for _ in range(400):
    if os.path.exists(os.path.join(q, ".swap_done")): break
    time.sleep(0.05)
"SWAPPED" if os.path.exists(os.path.join(q, ".swap_done")) else "NOSWAP"
>>
  print(a)
  let b = <<python
"SECOND"
>>
  file.write("$t", "{}")
  print("WROTE")
}
EOF2
            cp "$R/govern.json" "$W/keep.json"; cp "$R/govern.json.sig" "$W/keep.sig"
            start_swap_operator "$R"; run "$R" rl.naab; stop_swap_operators
            cp "$W/keep.json" "$R/govern.json"; cp "$W/keep.sig" "$R/govern.json.sig"
            if ! grep -qx SWAPPED <<<"$OUT" || ! grep -q "Config reloaded mid-run" <<<"$OUT"; then unm "PW-03[$t]" "no reload was seen: $(tail -3 <<<"$OUT" | tr '\n' ' ' | cut -c1-160)"
            elif [ "$RC" = 3 ] && grep -qF "$REFUSED" <<<"$OUT" && ! grep -qx WROTE <<<"$OUT"; then pass "PW-03[$t]" "after the reload, writing $t is refused"
            else fail "PW-03[$t]" "after the reload, $t was written (rc=$RC)" "$OUT"; fi
        done
    fi
    isolate_trust_store
fi

# --- PW-04: naab-gov diff -----------------------------------------------------
mk "$W/x"; mk "$W/y"; mk "$W/z" OTHER_NAME
D="$("$GOV" diff "$W/x/project/govern.json" "$W/y/project/govern.json" 2>&1)"; rc=$?
if [ "$rc" = 0 ]; then pass PW-04 "one project in two directories: no difference reported"
else fail PW-04 "two identical projects read as different (rc=$rc)" "$D"; fi
D="$("$GOV" diff "$W/x/project/govern.json" "$W/z/project/govern.json" 2>&1)"; rc=$?
if [ "$rc" = 1 ] && grep -q "PW_SECRET" <<<"$D"; then pass PW-04c "control: a loosened parent is reported"
else fail PW-04c "diff missed a loosened parent (rc=$rc)" "$D"; fi

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
