#!/usr/bin/env bash
# ============================================================
# test_oscage_probe.sh -- the Landlock probe measures, or says it cannot
#
# tools/oscage/probe.py (Bundle 24 PR 1, docs/plan-os-confinement.md) is a
# report-only instrument: on each CI runner it measures what OS-level
# confinement of polyglot code would rest on, before any of it is built. Its
# readings decide whether PRs 3 and 4 proceed, so the instrument is tested
# here: a reading it cannot make must say UNMEASURABLE, and a restriction that
# restricts nothing must read FAIL, never PASS.
#
# The suite never runs naab-lang (tests/self-audit/dead_interpreter_allowlist.txt,
# kind `tool`).
#
#   OP-00  the probe runs and writes a report; exit 0, or 2 only when it names
#          the arms whose controls did not hold (then UNMEASURABLE, loudly)
#   OP-01  --selftest: the classifier and the ABI reading on authored inputs
#   OP-01w the selftest passes on a simulated non-Linux, no-libc platform too
#          (build-windows runs this suite; its first run there failed a
#          Linux-only selftest check, at f2736af7)
#   OP-02  the report's shape: L0..L13 each exactly once, in order, each with
#          one outcome of PASS/FAIL/UNMEASURABLE/INFO; exit 2 if and only if
#          instrument_broken is non-empty; a markdown row per arm
#   OP-03  where L1 reads an ABI, the enforcement arms L2-L8 read PASS (L5 may
#          read UNMEASURABLE below ABI 4, by saying so). The positive control
#          that the arms CAN pass: without it OP-05's FAIL proves nothing.
#   OP-04  --plant-enosys (every Landlock syscall answers ENOSYS): L1 says
#          ENOSYS, every arm that needs Landlock reads UNMEASURABLE, none reads
#          PASS or FAIL, exit 0 -- an old kernel is a result, not a failure
#   OP-05  --plant-unenforced (restrict_self "succeeds" and restricts nothing):
#          L2 reads FAIL, exit 0 (a FAIL is a finding, not a broken instrument)
#   OP-05c CONTROL: in the same planted run, L9 reads UNMEASURABLE and defers
#          to L2 rather than marking the instrument broken
#   OP-06  --plant-control-fail (L2's granted read names a missing file): L2
#          reads UNMEASURABLE, is listed as broken, exit 2; L3 still PASS
#   OP-07  an unknown plant is refused (exit 2), so a misspelt control cannot
#          silently plant nothing
#   OP-08  not Linux, and no libc (as on a native Windows Python): L0 INFO,
#          L1..L13 UNMEASURABLE, exit 0
#   OP-09  the probe leaves nothing in TMPDIR (its work directory is removed
#          on every path above)
#
# OP-03, OP-05, OP-05c and OP-06 need a kernel that answers a Landlock ABI;
# elsewhere they read UNMEASURABLE. OP-04 and OP-09 need Linux. OP-00..02,
# OP-07 and OP-08 run everywhere python3 does.
#
# Kill table (each mutant of probe.py run through OSCAGE_PROBE=<copy>; the arms
# it turned red, observed on a Landlock ABI 7 kernel as root and as nobody):
#   M1  classify() ignores the controls              -> OP-01, OP-01w, OP-06
#   M2  ENOSYS read as ABI 1                         -> OP-01, OP-01w, OP-04
#   M3  main() returns 1 when no ABI                 -> OP-04, OP-08
#   M4  in_child() runs the arm in the probe itself  -> OP-00, OP-02, OP-09
#   M5  L6 reads the sibling thread as the subject   -> OP-03
#   M6  the unknown-plant guard removed              -> OP-07
#   M7  the work directory is not removed            -> OP-09
#   M8  the non-Linux branch removed                 -> OP-08
#   M9  L9 marks the instrument broken under a
#       restriction that restricts nothing           -> OP-05, OP-05c
#   M10 --json writes nothing                        -> OP-00, OP-02, OP-04, OP-08
#   M11 judge() reads an unreadable answer as "not
#       refused" (a FAIL)                            -> OP-01, OP-01w
#   M12 L7's route counter counts nothing            -> OP-03, OP-05, OP-05c
#   M13 path_beneath() packs fd before rights        -> OP-01, OP-01w, OP-03,
#                                                       OP-05, OP-05c, OP-06
#   M14 the planted-ENOSYS selftest check runs off
#       Linux too                                    -> OP-01w
#
# M11 is why judge() exists: L7 first called _posixsubprocess.fork_exec
# directly and read its error pipe once; CPython's child writes the report in
# pieces, and under load (four probes at once, as nobody) L7 read "OSError:"
# alone and reported FAIL -- 5 of 60 runs. A broken measurement must read
# UNMEASURABLE. That direct call then broke on CI (CPython 3.14 on
# ubuntu-26.04: "fork_exec expected 22 arguments, got 23"; 3.13 takes 23), so
# L7 now goes through subprocess and counts the route (M12).
#
# OSCAGE_PROBE overrides the probe's path, for the kill table only.
#
# A PASS line says "unmeasurable" in lower case: the upper-case word is the skip
# marker tests/helpers/skip_tally.sh and parallel.py count, and a PASS is not a skip.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
PROBE="${OSCAGE_PROBE:-$REPO/tools/oscage/probe.py}"

PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
skip() { SKIP=$((SKIP+1)); echo "  UNMEASURABLE [$1] $2"; }

ALL_ARMS="OP-00 OP-01 OP-01w OP-02 OP-03 OP-04 OP-05 OP-05c OP-06 OP-07 OP-08 OP-09"
finish() {
    echo ""
    echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
    [ "$FAIL" -eq 0 ]
    exit $?
}

echo "=== The Landlock probe measures, or says it cannot ==="

if ! command -v python3 >/dev/null 2>&1; then
    for id in $ALL_ARMS; do skip "$id" "python3 unavailable"; done
    finish
fi
if [ ! -f "$PROBE" ]; then
    bad "OP-00" "the probe is missing" "$PROBE"
    finish
fi

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-oscage-test.XXXXXX")" || exit 1
[ -n "$W" ] && [ -d "$W" ] || { echo "FATAL: no work dir" >&2; exit 1; }
trap 'rm -rf "${W:?}"' EXIT
mkdir -p "$W/tmp"

case "$(uname -s 2>/dev/null)" in
    Linux) LINUX=1 ;;
    *)     LINUX=0 ;;
esac

# The report is read from stdin as bytes, never by path: a native Windows
# python3 cannot open an MSYS path written inside its program text.
CHECK_PY='
import json, sys
mode = sys.argv[1]
r = json.loads(sys.stdin.buffer.read().decode("utf-8"))
arms = {a["id"]: a for a in r["arms"]}
out = lambda a: arms.get(a, {}).get("outcome", "MISSING")
summ = lambda a: arms.get(a, {}).get("summary", "")
LANDLOCK_ARMS = ["L%d" % i for i in range(2, 11)] + ["L12", "L13"]
if mode == "abi":
    print(r["abi"] if r["abi"] else "none")
elif mode == "shape":
    ids = [a["id"] for a in r["arms"]]
    want = ["L%d" % i for i in range(14)]
    errs = []
    if ids != want:
        errs.append("arm ids %s" % ids)
    for a in r["arms"]:
        if a.get("outcome") not in ("PASS", "FAIL", "UNMEASURABLE", "INFO"):
            errs.append("%s outcome %r" % (a["id"], a.get("outcome")))
        if not a.get("summary"):
            errs.append("%s has no summary" % a["id"])
    print("; ".join(errs) if errs else "ok")
elif mode == "broken":
    print(",".join(r["instrument_broken"]) or "none")
elif mode == "enforce":
    errs = []
    for a in ["L2", "L3", "L4", "L6", "L7", "L8"]:
        if out(a) != "PASS":
            errs.append("%s=%s (%s)" % (a, out(a), summ(a)))
    if out("L5") != "PASS" and not (out("L5") == "UNMEASURABLE" and "needs ABI 4" in summ("L5")):
        errs.append("L5=%s (%s)" % (out("L5"), summ("L5")))
    print("; ".join(errs) if errs else "ok")
elif mode == "enosys":
    errs = []
    if "ENOSYS" not in summ("L1"):
        errs.append("L1 says %r" % summ("L1"))
    for a in LANDLOCK_ARMS:
        if out(a) != "UNMEASURABLE":
            errs.append("%s=%s" % (a, out(a)))
    if any(x["outcome"] in ("PASS", "FAIL") for x in r["arms"]):
        errs.append("a PASS or FAIL under ENOSYS")
    if r["instrument_broken"]:
        errs.append("broken %s" % r["instrument_broken"])
    print("; ".join(errs) if errs else "ok")
elif mode == "outcome":
    print(out(sys.argv[2]))
elif mode == "summary":
    print(summ(sys.argv[2]))
elif mode == "nonlinux":
    errs = []
    if out("L0") != "INFO":
        errs.append("L0=%s" % out("L0"))
    for i in range(1, 14):
        if out("L%d" % i) != "UNMEASURABLE":
            errs.append("L%d=%s" % (i, out("L%d" % i)))
    print("; ".join(errs) if errs else "ok")
'
q() { python3 -c "$CHECK_PY" "$@" < "$REPORT"; }

# run_probe NAME ARGS...: runs the probe with TMPDIR inside the work dir;
# sets RC, REPORT, ERR.
run_probe() {
    local name="$1"; shift
    REPORT="$W/$name.json"; ERR="$W/$name.err"
    rm -f "$REPORT"
    TMPDIR="$W/tmp" python3 "$PROBE" --quiet --json "$REPORT" "$@" > "$W/$name.out" 2> "$ERR"
    RC=$?
}
has_report() { [ -s "$REPORT" ] && python3 -c "$CHECK_PY" shape < "$REPORT" > /dev/null 2>&1; }

# --- OP-00 / OP-02: the real run --------------------------------------------
run_probe real
REAL_RC=$RC
if ! has_report; then
    bad "OP-00" "no readable report (exit $RC)" "$(head -c 400 "$ERR")"
    bad "OP-02" "no report to check"
    REAL_REPORT=""
else
    REAL_REPORT="$REPORT"
    broken="$(q broken)"
    case "$RC" in
        0) [ "$broken" = "none" ] && ok "OP-00" "the probe ran and wrote a report (exit 0)" \
               || bad "OP-00" "exit 0 with broken arms" "$broken" ;;
        2) skip "OP-00" "the probe ran, but these arms' controls did not hold here: $broken" ;;
        *) bad "OP-00" "exit $RC (never 1 by design)" "$(head -c 400 "$ERR")" ;;
    esac
    shape="$(q shape)"
    if [ "$shape" != "ok" ]; then
        bad "OP-02" "malformed report" "$shape"
    elif [ "$RC" -eq 2 ] && [ "$broken" = "none" ]; then
        bad "OP-02" "exit 2 with nothing listed as broken"
    elif [ "$RC" -eq 0 ] && [ "$broken" != "none" ]; then
        bad "OP-02" "exit 0 with broken arms" "$broken"
    else
        md="$(TMPDIR="$W/tmp" python3 "$PROBE" --plant-enosys 2>/dev/null)"
        rows=0
        for i in $(seq 0 13); do
            case "$md" in *"| L$i "*) rows=$((rows+1)) ;; esac
        done
        if [ "$rows" -eq 14 ]; then
            ok "OP-02" "L0..L13 once each with one outcome; exit status matches the broken list; 14 table rows"
        else
            bad "OP-02" "the markdown table has $rows of 14 rows"
        fi
    fi
fi

# --- OP-01: selftest ---------------------------------------------------------
st="$(python3 "$PROBE" --selftest 2>&1)"; st_rc=$?
case "$st" in
    *"checks, 0 failed"*) [ "$st_rc" -eq 0 ] && ok "OP-01" "selftest: ${st##*selftest: }" \
                              || bad "OP-01" "selftest printed 0 failed but exited $st_rc" ;;
    *) bad "OP-01" "selftest failed (exit $st_rc)" "$(printf '%s' "$st" | tail -n 5)" ;;
esac

# --- OP-01w: the selftest off Linux --------------------------------------------
# The same simulation as OP-08: sys.platform changed after import, no libc.
stw="$(python3 -c '
import ctypes, runpy, sys
def no_libc(*a, **k):
    raise TypeError("expected str, bytes or os.PathLike object, not NoneType")
ctypes.CDLL = no_libc
g = runpy.run_path(sys.argv[1], run_name="oscage_probe")
sys.platform = "win32"
sys.exit(g["selftest"]())
' "$PROBE" 2>&1)"; stw_rc=$?
case "$stw" in
    *"checks, 0 failed"*) [ "$stw_rc" -eq 0 ] && ok "OP-01w" "selftest off Linux: ${stw##*selftest: }" \
                              || bad "OP-01w" "selftest off Linux printed 0 failed but exited $stw_rc" ;;
    *) bad "OP-01w" "selftest off Linux failed (exit $stw_rc)" "$(printf '%s' "$stw" | tail -n 5)" ;;
esac

# --- OP-03: the enforcement arms can pass ------------------------------------
ABI="none"
if [ -n "$REAL_REPORT" ]; then
    REPORT="$REAL_REPORT"; ABI="$(q abi)"
fi
if [ "$ABI" = "none" ]; then
    skip "OP-03" "no Landlock ABI here (L1: $( [ -n "$REAL_REPORT" ] && { REPORT="$REAL_REPORT"; q summary L1; } ))"
else
    REPORT="$REAL_REPORT"
    e="$(q enforce)"
    [ "$e" = "ok" ] && ok "OP-03" "ABI $ABI: L2-L8 read PASS with their controls" \
                    || bad "OP-03" "ABI $ABI, yet an enforcement arm did not read PASS" "$e"
fi

# --- OP-04: no Landlock is a result ------------------------------------------
if [ "$LINUX" -eq 1 ]; then
    run_probe enosys --plant-enosys
    if ! has_report; then
        bad "OP-04" "no readable report (exit $RC)" "$(head -c 400 "$ERR")"
    else
        e="$(q enosys)"
        if [ "$RC" -ne 0 ]; then
            bad "OP-04" "exit $RC under ENOSYS (an old kernel must exit 0)" "$e"
        elif [ "$e" != "ok" ]; then
            bad "OP-04" "an arm judged Landlock it does not have" "$e"
        else
            ok "OP-04" "ENOSYS: L1 says so, every Landlock arm reads unmeasurable, none PASS or FAIL, exit 0"
        fi
    fi
else
    skip "OP-04" "not Linux (the plant answers for the Linux syscalls)"
fi

# --- OP-05 / OP-05c / OP-06: plants on a Landlock kernel ----------------------
if [ "$ABI" = "none" ]; then
    skip "OP-05" "no Landlock ABI here"
    skip "OP-05c" "no Landlock ABI here"
    skip "OP-06" "no Landlock ABI here"
else
    run_probe unenforced --plant-unenforced
    if ! has_report; then
        bad "OP-05" "no readable report (exit $RC)" "$(head -c 400 "$ERR")"
        bad "OP-05c" "no report to check"
    else
        l2="$(q outcome L2)"; l9="$(q outcome L9)"; broken="$(q broken)"
        if [ "$l2" = "FAIL" ] && [ "$RC" -eq 0 ]; then
            ok "OP-05" "a restriction that restricts nothing reads FAIL (L2), exit 0"
        else
            bad "OP-05" "L2=$l2, exit $RC" "$(q summary L2)"
        fi
        if [ "$l9" = "UNMEASURABLE" ] && [ "$broken" = "none" ]; then
            ok "OP-05c" "L9 defers to L2's FAIL instead of reporting a broken instrument"
        else
            bad "OP-05c" "L9=$l9, broken: $broken" "$(q summary L9)"
        fi
    fi

    run_probe controlfail --plant-control-fail
    if ! has_report; then
        bad "OP-06" "no readable report (exit $RC)" "$(head -c 400 "$ERR")"
    else
        l2="$(q outcome L2)"; l3="$(q outcome L3)"; broken="$(q broken)"
        if [ "$l2" = "UNMEASURABLE" ] && [ "$RC" -eq 2 ] && [ "$l3" = "PASS" ]; then
            case ",$broken," in
                *,L2,*) ok "OP-06" "a control that did not hold: L2 reads unmeasurable and broken, exit 2; L3 unaffected" ;;
                *)      bad "OP-06" "L2 not listed as broken" "$broken" ;;
            esac
        else
            bad "OP-06" "L2=$l2, L3=$l3, exit $RC (want UNMEASURABLE, PASS, 2)" "$(q summary L2)"
        fi
    fi
fi

# --- OP-07: an unknown plant is refused --------------------------------------
TMPDIR="$W/tmp" python3 "$PROBE" --plant-enosis > "$W/p7.out" 2> "$W/p7.err"; rc=$?
p7="$(cat "$W/p7.err")"
case "$p7" in
    *"unknown plant"*) [ "$rc" -eq 2 ] && ok "OP-07" "a misspelt plant is refused (exit 2)" \
                           || bad "OP-07" "refused with exit $rc" ;;
    *) bad "OP-07" "a misspelt plant was accepted (exit $rc)" "$p7" ;;
esac

# --- OP-08: not Linux, no libc ------------------------------------------------
# sys.platform is changed AFTER import (stdlib modules read it as they load),
# and ctypes.CDLL raises TypeError as on a native Windows Python.
REPORT="$W/nonlinux.json"
TMPDIR="$W/tmp" python3 -c '
import ctypes, runpy, sys
def no_libc(*a, **k):
    raise TypeError("expected str, bytes or os.PathLike object, not NoneType")
ctypes.CDLL = no_libc
g = runpy.run_path(sys.argv[1], run_name="oscage_probe")
sys.platform = "win32"
sys.exit(g["main"](["--quiet", "--json", sys.argv[2]]))
' "$PROBE" "$REPORT" > "$W/p8.out" 2> "$W/p8.err"; rc=$?
if ! has_report; then
    bad "OP-08" "no readable report (exit $rc)" "$(head -c 400 "$W/p8.err")"
else
    e="$(q nonlinux)"
    if [ "$rc" -eq 0 ] && [ "$e" = "ok" ]; then
        ok "OP-08" "not Linux, no libc: L0 INFO, L1..L13 read unmeasurable, exit 0"
    else
        bad "OP-08" "exit $rc" "$e"
    fi
fi

# --- OP-09: nothing left behind ----------------------------------------------
if [ "$LINUX" -eq 1 ]; then
    left="$(ls -A "$W/tmp" 2>/dev/null)"
    [ -z "$left" ] && ok "OP-09" "every run removed its work directory" \
                   || bad "OP-09" "left in TMPDIR" "$left"
else
    skip "OP-09" "not Linux (no work directory is made)"
fi

finish
