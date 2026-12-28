#!/usr/bin/env bash
# ============================================================
# test_parallel_runner.sh -- tools/testrunner/parallel.py reports what ran, faithfully
#
# The runner is report-only and earns trust only by agreeing with
# run-all-tests.sh. Every property below is something a parallel runner can
# get wrong silently, and each is paired with a control showing the check can
# fail (docs/investigation-method.md, "a negative result without a positive
# control is not a result").
#
# Runs against a stand-in repo -- a copy of tools/testrunner next to a fake
# run-all-tests.sh that lists hand-made units -- so each property can be forced
# both ways without the real suite. The runner derives REPO from its own path.
#
#   PR-01  every listed unit runs and is counted (completeness)
#   PR-02  verdicts follow run-all-tests.sh's policy: rc 0 PASS, other FAIL,
#          124 on a plain suite TIMEOUT, 124 on the absorb kind SKIP-TIMEOUT;
#          the runner exits non-zero when anything failed
#   PR-03  isolation: a file one unit writes to $HOME does not reach a later one
#   PR-03c CONTROL: the same pair under --shared --jobs 1 DOES leak, so PR-03
#          can fail
#   PR-04  a file a unit leaves in its HOME is reported; engine and toolchain
#          state (caches, security log) is reported apart, not as a leftover
#   PR-05  an EXCLUSIVE unit overlaps no other unit
#   PR-05c CONTROL: two ordinary units under --jobs 2 DO overlap, so PR-05's
#          "no overlap" is not true of every schedule
#   PR-06  compare flags an exit-status difference and a skip-marker difference
#   PR-06c CONTROL: compare of a result with itself is EQUIVALENT
#   PR-08  a SKIP marker is counted when the suite colours it (a colour code
#          directly before the word defeats a word-boundary match)
#   PR-09  a process a unit leaves running is reported and stopped
#   PR-09c CONTROL: the same leftover process is really alive while the unit
#          runs, so PR-09's "stopped" is the runner's doing
#   PR-10  --unit-env NAME=VALUE gives every unit its own value ({unit} = the
#          unit's index and key), so no two units share one -- codemap coverage
#          gives each unit its own GCOV_PREFIX this way
#   PR-10c CONTROL: without --unit-env the variable is not set at all
#   PR-11  results.json records the run's SELECTION -- mode.only and
#          mode.naab_phase -- because units_listed is counted after --only
#          filters; codemap coverage reads them to tell a partial run from a
#          whole-suite one
#   PR-11c CONTROL: without --only or --no-naab-phase the same fields read
#          only=None, naab_phase=True
#   PR-07  the real run-all-tests.sh list mode refuses any phase but shell, and
#          lists the units this suite is registered among (itself included)
#   PR-12  its shell-1 and shell-2 are the shell phase between them, and
#   PR-12b the Windows job runs both, and the .naab programs (A363)
#   PR-13  the blocks the Windows job runs a half in are the whole half between
#          them, whichever half it is
#   PR-14  a block runs its own units and names no other, fails with one of its
#          own and not with another block's (c: the whole phase fails); a block
#          past the last unit, or one that cannot be read, is an error
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"

PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2"; }

echo "=== The parallel runner reports what ran, faithfully ==="

if ! command -v python3 >/dev/null 2>&1 || ! command -v timeout >/dev/null 2>&1; then
    for id in PR-01 PR-02 PR-03 PR-03c PR-04 PR-05 PR-05c PR-06 PR-06c PR-07 PR-08 PR-09 PR-09c PR-10 PR-10c PR-11 PR-11c PR-13 PR-14; do
        skip "$id" "python3 or timeout unavailable (UNMEASURABLE)"; done
    echo ""; echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"; exit 0
fi
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        for id in PR-01 PR-02 PR-03 PR-03c PR-04 PR-05 PR-05c PR-06 PR-06c PR-07 PR-08 PR-09 PR-09c PR-10 PR-10c PR-11 PR-11c PR-13 PR-14; do
            skip "$id" "the runner is POSIX-only (UNMEASURABLE here)"; done
        echo ""; echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"; exit 0 ;;
esac

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-prunner.XXXXXX")" || exit 1
[ -n "$W" ] && [ -d "$W" ] || { echo "FATAL: no work dir" >&2; exit 1; }
trap 'rm -rf "$W"' EXIT

# The runner's own HOME: --shared runs units in it, so it must never be the
# real one. TMPDIR too: the runner keeps a unit's leftovers for inspection and
# list mode creates a capture dir, so both must land inside $W to be removed.
export HOME="$W/realhome"; mkdir -p "$HOME"
export TMPDIR="$W/tmp"; mkdir -p "$TMPDIR"

F="$W/fake"
mkdir -p "$F/tools" "$F/u" "$F/tests/self-audit"
cp -r "$REPO/tools/testrunner" "$F/tools/"
git -C "$F" init -q 2>/dev/null

# units: name -> body. Each fake unit is a bash script under $F/u/.
mk() { printf '#!/usr/bin/env bash\n%s\n' "$2" > "$F/$1"; }
# The fake run-all-tests.sh: list mode writes the plan in $F/plan; the naab phase is skipped
# with --no-naab-phase throughout.
write_plan() {  # lines: kind<TAB>timeout<TAB>path
    printf '%s\n' "$@" > "$F/plan"
    cat > "$F/run-all-tests.sh" <<'EOF'
#!/usr/bin/env bash
[ -n "${NAAB_TEST_LIST:-}" ] || { echo "fake runner: list mode only" >&2; exit 1; }
cat "$(dirname "$0")/plan" >> "$NAAB_TEST_LIST"
EOF
}
T=$'\t'
runp() { python3 "$F/tools/testrunner/parallel.py" run --no-naab-phase --out "$W/out" "$@" > "$W/run.out" 2>&1; }
jq_py() { python3 -c "import json,sys;d=json.load(sys.stdin);$1" < "$W/out/results.json"; }

# --- PR-01 / PR-02 -------------------------------------------------------------
mk u/pass.sh 'exit 0'
mk u/fail.sh 'exit 1'
mk u/hang.sh 'sleep 30'
mk u/absorb.sh 'sleep 30'
write_plan "shell${T}60s${T}u/pass.sh" "shell${T}60s${T}u/fail.sh" \
           "shell${T}1s${T}u/hang.sh" "shell-skip124${T}1s${T}u/absorb.sh"
runp --jobs 2; rc=$?
got=$(jq_py "print(d['units_listed'], d['units_run'])" 2>/dev/null)
if [ "$got" = "4 4" ]; then ok "PR-01" "all 4 listed units ran and were counted"
else bad "PR-01" "listed/run mismatch" "got: '$got'"; fi

got=$(jq_py "print(' '.join(r['key'].split('/')[-1]+'='+r['verdict'] for r in d['results']))" 2>/dev/null)
if [ "$got" = "pass.sh=PASS fail.sh=FAIL hang.sh=TIMEOUT absorb.sh=SKIP-TIMEOUT" ] && [ "$rc" -ne 0 ]; then
    ok "PR-02" "verdicts follow run-all-tests.sh's policy, and a failure fails the runner"
else bad "PR-02" "verdict mapping or exit status wrong" "rc=$rc got: '$got'"; fi

# --- PR-03 / PR-03c --------------------------------------------------------------
mk u/writer.sh 'echo leaked > "$HOME/marker"'
mk u/reader.sh '[ ! -e "$HOME/marker" ]'
write_plan "shell${T}60s${T}u/writer.sh" "shell${T}60s${T}u/reader.sh"
runp --jobs 1
got=$(jq_py "print([r['verdict'] for r in d['results'] if r['key']=='u/reader.sh'][0])" 2>/dev/null)
if [ "$got" = "PASS" ]; then ok "PR-03" "a file written to one unit's HOME does not reach the next"
else bad "PR-03" "state leaked between isolated units" "reader: $got"; fi

rm -f "$HOME/marker"
runp --jobs 1 --shared
got=$(jq_py "print([r['verdict'] for r in d['results'] if r['key']=='u/reader.sh'][0])" 2>/dev/null)
if [ "$got" = "FAIL" ]; then ok "PR-03c" "CONTROL: with a shared HOME the same pair DOES leak, so PR-03 can fail"
else bad "PR-03c" "control saw no leak -- the probe cannot detect one" "reader: $got"; fi
rm -f "$HOME/marker"

# --- PR-10 / PR-10c -----------------------------------------------------------------
mkdir -p "$W/seen"
mk u/env_a.sh 'printf "%s" "${PER_UNIT-unset}" > "'"$W"'/seen/a"'
mk u/env_b.sh 'printf "%s" "${PER_UNIT-unset}" > "'"$W"'/seen/b"'
write_plan "shell${T}60s${T}u/env_a.sh" "shell${T}60s${T}u/env_b.sh"
runp --jobs 2 --unit-env 'PER_UNIT=/gcda/{unit}'
a=$(cat "$W/seen/a" 2>/dev/null); b=$(cat "$W/seen/b" 2>/dev/null)
if [[ "$a" == /gcda/*env_a.sh && "$b" == /gcda/*env_b.sh && "$a" != "$b" ]]; then
    ok "PR-10" "each unit gets its own value: $a, $b"
else
    bad "PR-10" "--unit-env did not give each unit its own value" "a='$a' b='$b'"
fi
rm -f "$W/seen/a" "$W/seen/b"
runp --jobs 2
a=$(cat "$W/seen/a" 2>/dev/null); b=$(cat "$W/seen/b" 2>/dev/null)
if [ "$a" = "unset" ] && [ "$b" = "unset" ]; then ok "PR-10c" "CONTROL: without --unit-env the variable is not set"
else bad "PR-10c" "the variable leaked in without --unit-env (or the probe never ran)" "a='$a' b='$b'"; fi

# --- PR-11 / PR-11c -----------------------------------------------------------------
runp --jobs 1 --only env_a
got=$(jq_py "m=d['mode']; print(m.get('only'), m.get('naab_phase'), d['units_listed'])" 2>/dev/null)
if [ "$got" = "env_a False 1" ]; then ok "PR-11" "results.json records --only and the skipped .naab phase"
else bad "PR-11" "the run's selection is not recorded" "got: '$got'"; fi
python3 "$F/tools/testrunner/parallel.py" run --jobs 1 --out "$W/out" > "$W/run.out" 2>&1
got=$(jq_py "m=d['mode']; print(m.get('only', 'absent'), m.get('naab_phase', 'absent'), d['units_listed'])" 2>/dev/null)
if [ "$got" = "None True 3" ]; then ok "PR-11c" "CONTROL: a whole run records no selection and the .naab phase"
else bad "PR-11c" "a whole run's selection fields are wrong" "got: '$got'"; fi

# --- PR-04 --------------------------------------------------------------------------
mk u/litter.sh 'echo x > "$HOME/junk.txt"; mkdir -p "$HOME/.naab/cache"; echo m > "$HOME/.naab/cache/metadata.txt"'
write_plan "shell${T}60s${T}u/litter.sh"
runp --jobs 1
got=$(jq_py "r=d['results'][0];print(','.join(r['left_in_home'])+'|'+','.join(r['home_state']))" 2>/dev/null)
case "$got" in
    "junk.txt|"*metadata.txt*) ok "PR-04" "a unit's leftover is reported; engine/toolchain state is kept apart" ;;
    *) bad "PR-04" "leftovers misreported" "got: '$got'" ;;
esac

# --- PR-05 / PR-05c ----------------------------------------------------------------------
# A unit at an EXCLUSIVE path records its window; ordinary units sleep long
# enough that any overlap with it would be visible.
mk tests/self-audit/test_prescan_canaries.sh 'date +%s.%N > "$PR_STAMP.excl.start"; sleep 1; date +%s.%N > "$PR_STAMP.excl.end"'
mk u/slowA.sh 'date +%s.%N > "$PR_STAMP.A.start"; sleep 2; date +%s.%N > "$PR_STAMP.A.end"'
mk u/slowB.sh 'date +%s.%N > "$PR_STAMP.B.start"; sleep 2; date +%s.%N > "$PR_STAMP.B.end"'
export PR_STAMP="$W/stamp"
write_plan "shell${T}60s${T}tests/self-audit/test_prescan_canaries.sh" \
           "shell${T}60s${T}u/slowA.sh" "shell${T}60s${T}u/slowB.sh"
runp --jobs 3
overlap() {  # $1 $2 -> "yes" when the two recorded windows overlap
    python3 - "$PR_STAMP" "$1" "$2" <<'PY'
import sys
base, a, b = sys.argv[1:]
r = lambda n, e: float(open("%s.%s.%s" % (base, n, e)).read())
print("yes" if r(a, "start") < r(b, "end") and r(b, "start") < r(a, "end") else "no")
PY
}
e1=$(overlap excl A 2>/dev/null); e2=$(overlap excl B 2>/dev/null); ab=$(overlap A B 2>/dev/null)
if [ "$e1" = no ] && [ "$e2" = no ]; then ok "PR-05" "the exclusive unit overlapped nothing"
else bad "PR-05" "an exclusive unit ran alongside another" "excl/A=$e1 excl/B=$e2"; fi
if [ "$ab" = yes ]; then ok "PR-05c" "CONTROL: ordinary units under --jobs 3 DO overlap, so PR-05 can fail"
else bad "PR-05c" "ordinary units never overlapped -- PR-05 proves nothing" "A/B=$ab"; fi
unset PR_STAMP

# --- PR-08 ----------------------------------------------------------------------------
mk u/colour.sh 'printf "  \033[1;33mSKIP\033[0m [X-01] coloured\n  SKIP [X-02] plain\n"'
write_plan "shell${T}60s${T}u/colour.sh"
runp --jobs 1
got=$(jq_py "print(d['results'][0]['skip_markers'])" 2>/dev/null)
if [ "$got" = "2" ]; then ok "PR-08" "a coloured skip marker is counted alongside a plain one"
else bad "PR-08" "skip markers miscounted" "expected 2, got '$got'"; fi

# --- PR-09 / PR-09c --------------------------------------------------------------------
# The leftover is a sleep with a unique duration, so it cannot be confused with
# anything else on the machine; it records its own pid for the control.
if [ -d /proc ]; then
    mark="77.$$"
    mk u/leak.sh "sleep $mark & echo \$! > \"\$PR_LEAK\"; sleep 1; kill -0 \$(cat \"\$PR_LEAK\") && echo ALIVE_DURING_UNIT"
    export PR_LEAK="$W/leak.pid"
    write_plan "shell${T}60s${T}u/leak.sh"
    runp --jobs 1
    got=$(jq_py "print(','.join(d['results'][0].get('left_running', [])))" 2>/dev/null)
    lpid=$(cat "$PR_LEAK" 2>/dev/null)
    # Alive = present and not a zombie. kill -0 succeeds on a zombie, and in a
    # container whose PID 1 does not reap, a killed orphan stays a zombie.
    alive() { [ -r "/proc/$1/stat" ] && [ "$(sed 's/.*) //' "/proc/$1/stat" | cut -d' ' -f1)" != Z ]; }
    if [ "$got" = "sleep" ] && [ -n "$lpid" ] && ! alive "$lpid"; then
        ok "PR-09" "a process left running by a unit is reported (sleep) and stopped"
    else bad "PR-09" "leftover not reported or still alive" "reported='$got' pid=$lpid alive=$(alive "$lpid" && echo yes || echo no)"; fi
    if grep -q ALIVE_DURING_UNIT "$W/out/logs/"*leak* 2>/dev/null; then
        ok "PR-09c" "CONTROL: the leftover was alive while the unit ran"
    else bad "PR-09c" "the leftover never ran -- PR-09 proves nothing"; fi
    [ -n "$lpid" ] && kill "$lpid" 2>/dev/null
    unset PR_LEAK
else
    skip "PR-09" "no /proc -- leftover processes cannot be enumerated (UNMEASURABLE)"
    skip "PR-09c" "no /proc (UNMEASURABLE)"
fi

# --- PR-06 / PR-06c -------------------------------------------------------------------------
mkj() {  # $1 file, $2 rc of u/a.sh, $3 skips of u/b.sh
    printf '{"results":[{"key":"u/a.sh","rc":%s,"skip_markers":0},{"key":"u/b.sh","rc":0,"skip_markers":%s}]}\n' "$2" "$3" > "$1"
}
mkj "$W/ref.json" 0 0; mkj "$W/cand.json" 1 2
cmp_out=$(python3 "$F/tools/testrunner/parallel.py" compare "$W/ref.json" "$W/cand.json"); crc=$?
case "$cmp_out" in
    *"Exit status differs: 1"*"u/a.sh"*"Skip-marker count differs: 1"*"u/b.sh"*"NOT EQUIVALENT"*)
        [ "$crc" -ne 0 ] && ok "PR-06" "compare flags both an exit-status and a skip-marker difference" \
                         || bad "PR-06" "compare found the differences but exited 0" ;;
    *) bad "PR-06" "compare missed a difference" "$(printf '%s' "$cmp_out" | tail -5)" ;;
esac
cmp_out=$(python3 "$F/tools/testrunner/parallel.py" compare "$W/ref.json" "$W/ref.json"); crc=$?
case "$cmp_out" in
    *EQUIVALENT) [ "$crc" -eq 0 ] && ok "PR-06c" "CONTROL: a result compared with itself is EQUIVALENT" \
                                  || bad "PR-06c" "self-compare exited non-zero" ;;
    *) bad "PR-06c" "self-compare not equivalent" ;;
esac

# --- PR-07: the real run-all-tests.sh ------------------------------------------------------------
if [ ! -f "$REPO/build/naab-lang" ]; then
    skip "PR-07" "no build/naab-lang -- run-all-tests.sh refuses to start (UNMEASURABLE)"
else
    L="$W/real-plan.tsv"
    ( cd "$REPO" && NAAB_TEST_PHASE=naab NAAB_TEST_LIST="$L" bash run-all-tests.sh > "$W/l1.out" 2>&1 ); r1=$?
    ( cd "$REPO" && NAAB_TEST_PHASE=shell NAAB_TEST_LIST="$L" bash run-all-tests.sh > "$W/l2.out" 2>&1 ); r2=$?
    n=$(wc -l < "$L" 2>/dev/null | tr -d ' ')
    if [ "$r1" -ne 0 ] && [ "$r2" -eq 0 ] && [ "${n:-0}" -ge 100 ] \
       && grep -q "tests/self-audit/test_parallel_runner.sh" "$L" \
       && grep -q "^shell-skip124${T}" "$L" && grep -q "^python${T}" "$L"; then
        ok "PR-07" "list mode refuses the naab phase and lists $n units, every kind, this suite among them"
    else bad "PR-07" "list mode wrong" "naab-phase rc=$r1 shell rc=$r2 units=${n:-none}"; fi

    # PR-12: the Windows job runs the shell phase in two halves (A363). Between
    # them they are the whole phase, and each is a real part of it.
    for h in 1 2; do ( cd "$REPO" && NAAB_TEST_PHASE=shell-$h NAAB_TEST_LIST="$W/half$h.tsv" bash run-all-tests.sh > "$W/h$h.out" 2>&1 ); done
    h1=$(wc -l < "$W/half1.tsv" 2>/dev/null | tr -d ' '); h2=$(wc -l < "$W/half2.tsv" 2>/dev/null | tr -d ' ')
    if [ "${h1:-0}" -ge 100 ] && [ "${h2:-0}" -ge 100 ] && cat "$W/half1.tsv" "$W/half2.tsv" | cmp -s - "$L"; then
        ok "PR-12" "the two halves of the shell phase ($h1 + $h2 units) are the whole of it"
    else bad "PR-12" "the halves of the shell phase are not the whole" "whole ${n:-none}, halves ${h1:-none} + ${h2:-none}"; fi

    blocks="$(sed -n 's/.* NAAB_TEST_UNITS=\([0-9-]*\) .*/\1/p' "$REPO/.github/workflows/windows.yml")"; got=""
    for h in 1 2; do
        : > "$W/blocks$h.tsv"
        for b in $blocks; do ( cd "$REPO" && NAAB_TEST_PHASE=shell-$h NAAB_TEST_UNITS=$b NAAB_TEST_LIST="$W/blocks$h.tsv" bash run-all-tests.sh >/dev/null 2>&1 ) || got+=" shell-$h/$b:error"; done
        cmp -s "$W/blocks$h.tsv" "$W/half$h.tsv" || got+=" shell-$h:$(wc -l < "$W/blocks$h.tsv")"
    done
    if [ -z "$got" ] && [ "$(wc -w <<<"$blocks")" -ge 2 ]; then ok "PR-13" "the blocks $(tr '\n' ' ' <<<"$blocks")are each half whole ($h1 and $h2 units)"
    else bad "PR-13" "the Windows job's blocks are not its halves:$got" "blocks: ${blocks:-none}, halves ${h1:-none} + ${h2:-none}"; fi
fi

# --- PR-14: the real runner over three planted suites, the second one failing ----------------
B="$W/blocks"; mkdir -p "$B/build" "$B/tests/helpers" "$B/tests/governance_v4" "$B/home"
cp "$REPO/run-all-tests.sh" "$B/"; cp "$REPO"/tests/helpers/*.sh "$B/tests/helpers/"
printf '#!/bin/sh\nexit 0\n' > "$B/build/naab-lang"; chmod +x "$B/build/naab-lang"
for i in 1 2 3; do printf 'touch ran%s; [ %s != 2 ]\n' $i $i > "$B/tests/governance_v4/test_planted$i.sh"; done
printf 'touch ran3; [ -z "${NAAB_TEST_UNITS:-}" ]\n' > "$B/tests/governance_v4/test_planted3.sh"   # a suite may start this runner itself
printf 'touch ran1; sleep 15 > /dev/null 2>&1 &\n' > "$B/tests/governance_v4/test_planted1.sh"   # what it leaves running must not hold the step
block() {  # UNITS [PHASE] -> what it exits with, which ran, which it names
    rm -f "$B"/ran?
    out="$(cd "$B" && HOME="$B/home" NAAB_TEST_PHASE="${2:-shell-2}" NAAB_TEST_UNITS="$1" timeout 120 bash run-all-tests.sh 2>&1 </dev/null)"; rc=$?
    ran="$(cd "$B" && ls ran? 2>/dev/null | tr -d 'ran\n')"; named="$(grep -o 'planted[0-9]' <<<"$out" | tr -dc '0-9\n' | sort -u | tr -d '\n')"
    got+=" [$1]$rc/$ran/$named"
}
got=""; block ""; before=$SECONDS; block 1-1; [ $((SECONDS - before)) -lt 12 ] || got+="slow"; block 2-2; block 3-; block 1-2; block 4-; block 0-5; block x; block 1-2 naab
if [ "$got" = " []1/123/123 [1-1]0/1/1 [2-2]1/2/2 [3-]0/3/3 [1-2]1/12/12 [4-]1// [0-5]1// [x]1// [1-2]1//" ]; then
    ok "PR-14" "a block runs its own suites, names no other, and is judged by them alone; an empty or unreadable one is an error"
else bad "PR-14" "blocks: exit/ran/named" "$got"; fi
# ... and the workflow runs each of them, and the .naab programs.
WF="$REPO/.github/workflows/windows.yml"
missing=""
grep -qE 'NAAB_TEST_PHASE=shell-\$\{\{ matrix\.part \}\}' "$WF" || missing="$missing shell-\${{ matrix.part }}"
grep -qE '^ *part: \[1, 2\]' "$WF" || missing="$missing part:[1,2]"
grep -qE 'NAAB_TEST_PHASE=naab ' "$WF" || missing="$missing naab"
grep -qE '^  build-windows:' "$WF" && grep -qE '^    needs: windows-tests' "$WF" || missing="$missing build-windows"
if [ -z "$missing" ]; then ok "PR-12b" "windows.yml runs both halves and the .naab programs, under the required check's name"
else bad "PR-12b" "windows.yml leaves out:$missing" ""; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
