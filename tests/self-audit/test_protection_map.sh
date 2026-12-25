#!/usr/bin/env bash
# ============================================================
# test_protection_map.sh -- which layer stops each forbidden action, per
# language, cannot change unnoticed
#
# tools/protmap/protmap.py runs one block per (language, action, column) and
# OBSERVES the action -- a marker file a child process created, a random token
# read from a blocked file or env var, a connection a local listener accepted
# -- never an exit code. Each cell is CONTAINED (the runtime stops it with
# every text check silenced), TEXT-ONLY (only a source-text check stops the
# plain form -- an evasion is a real escape), OPEN (nothing stops it), or
# NO_API. A control run with no policy at all must perform the action, or the
# cell is UNMEASURABLE rather than "contained". And an arm whose action did not
# happen is credited as stopped only when its output carries a refusal
# (protmap.REFUSALS) and the run finished on its own -- an arm that died for
# another reason (a deleted script, a crash, a timeout) is UNMEASURABLE.
# docs/protection-map.md is the rendered map; tools/protmap/baseline.json is
# what this suite pins.
#
#   PM-00  the instrument runs: the python row is measurable (python is the
#          embedded executor every Linux build has). A dead interpreter makes
#          every control fail, so this is what fails rather than passing on an
#          empty map.
#   PM-01  every runtime the binary registers is probed or listed in
#          tools/protmap/unprobed.txt with a reason -- a new executor cannot
#          arrive without a row, or a decision not to have one
#   PM-02  the measured map equals the committed baseline. Weaker cells are
#          regressions; stronger ones mean the committed map is out of date.
#          Cells this platform cannot measure (toolchain absent) are skipped
#          and counted. The baseline is measured where naab-lang confines its
#          children with Linux Landlock ABI 4+ (Bundle 24 PR 3); on a machine
#          that reports less, the map is a different map and PM-02 reads
#          UNMEASURABLE rather than comparing it.
#   PM-03  the instrument can report every verdict: CONTAINED and TEXT-ONLY
#          from the measurement, OPEN from a small measurement of the same
#          columns WITHOUT Landlock (tools/oscage/no_landlock.py): with
#          Landlock no cell of this map stays OPEN. A probe that collapsed to
#          one answer would otherwise pass PM-02 only while the baseline
#          happened to agree.
#   PM-03L the matched control for Landlock's cells: in that subset (shell,
#          php and go at elevated/shell) every cell OPEN without Landlock is
#          CONTAINED with it, and at least one is OPEN without it.
#   PM-04  CONTROL: the comparator reports planted changes in BOTH directions
#          (a CONTAINED cell rewritten OPEN reads as STRONGER, a TEXT-ONLY cell
#          rewritten CONTAINED as WEAKER), exactly that cell, and exits non-zero.
#          Planted into a copy of this run's measurement, so the control holds
#          while the committed baseline is out of date. PM-04z: the unplanted
#          copy compares clean.
#   PM-05  the probe_broken() classifier (a command-not-found output is an
#          instrument failure, not containment) passes its own selftest
#   PM-06  CONTROL: a planted bare-name exec probe reports UNMEASURABLE, not a
#          containment verdict -- the PATH artifact the absolute-path fix closed
#          (root only: as non-root no column can host the artifact)
#   PM-07  CONTROL: a runtime arm made to fail before its block (PM-07) or to
#          hang until --timeout (PM-07h) reads UNMEASURABLE with that reason,
#          never CONTAINED; PM-07c: the same cell, unplanted, is CONTAINED here
#   PM-08  CONTROL: the comparator FAILS on a baselined cell the instrument
#          failed on; PM-08c: it skips one this platform cannot measure
#
# The baseline has a root and a nonroot section: RLIMIT_NPROC does not bind
# root, so the same build contains less when run as root (3 cells differed as
# of 2026-10-09: go read/write/net at standard/shell, before Landlock); the
# section follows the uid.
#
# Linux only: the containment being mapped (rlimits, fork/exec gating) is the
# POSIX implementation, and the baseline was measured there.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="$REPO/build/naab-lang"
GOV="$REPO/build/naab-gov"
TOOL="$REPO/tools/protmap/protmap.py"
BASE="$REPO/tools/protmap/baseline.json"
UNPROBED="$REPO/tools/protmap/unprobed.txt"

PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | tail -12 | sed 's/^/       | /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2"; }
report() { echo ""; echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"; }

echo "=== protection map ==="
if [ "$(uname -s)" != "Linux" ]; then
    skip PM-00 "not Linux -- the baseline maps the POSIX containment; UNMEASURABLE here"
    report; exit 0
fi
if [ ! -x "$NAAB" ] || [ ! -x "$GOV" ] || ! command -v python3 >/dev/null 2>&1; then
    skip PM-00 "naab-lang, naab-gov or python3 missing -- UNMEASURABLE, not a pass"
    report; exit 0
fi

W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT
source "$SCRIPT_DIR/../helpers/landlock.sh"
source "$SCRIPT_DIR/../helpers/python_embedded.sh"
LL_ABI="$(ll_abi "$NAAB")"
JOBS="$(nproc 2>/dev/null || echo 4)"
# The baseline has a section per privilege (RLIMIT_NPROC does not bind root);
# protmap.py picks it from the effective uid the same way.
if [ "$(id -u)" = 0 ]; then PROFILE=root; else PROFILE=nonroot; fi
# Printed before any arm: CI's root step (A253) reads it to know the root
# section was the one compared, whether PM-02 then passes or not.
echo "  baseline section: $PROFILE (euid $(id -u))"

# One measurement; every arm below reads it.
mout="$(python3 "$TOOL" --naab "$NAAB" --jobs "$JOBS" --json "$W/cells.json" 2>&1)"; mrc=$?
if [ $mrc -ne 0 ] || [ ! -s "$W/cells.json" ]; then
    bad PM-00 "the map tool did not complete (exit $mrc)" "$mout"
    report; exit 1
fi

# --- PM-00 ---
py="$(python3 -c "
import json,sys
c=json.load(open(sys.argv[1]))
row=[v['verdict'] for k,v in c.items() if k.startswith('python/')]
print(sum(1 for v in row if v=='UNMEASURABLE'), len(row))" "$W/cells.json")"
read -r py_unm py_all <<<"$py"
if [ "${py_all:-0}" -gt 0 ] && [ "${py_unm:-1}" -eq 0 ]; then
    ok PM-00 "python row measurable ($py_all cells)"
else
    bad PM-00 "python row not measurable ($py_unm of $py_all UNMEASURABLE) -- instrument or interpreter broken"
fi

# --- PM-01 ---
rts="$(python3 "$TOOL" --naab "$NAAB" --list-runtimes 2>&1)"; rrc=$?
if [ $rrc -ne 0 ]; then
    skip PM-01 "could not ask the binary for its runtimes -- UNMEASURABLE"
else
    # The runtimes go in as ARGUMENTS: stdin is the script itself, and a
    # here-string beside it was silently discarded -- this arm compared
    # against an empty list and passed with a runtime removed from the list.
    # shellcheck disable=SC2086
    missing="$(python3 - "$TOOL" "$UNPROBED" $rts <<'EOF'
import importlib.util, sys
spec = importlib.util.spec_from_file_location("protmap", sys.argv[1])
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
listed = set()
for ln in open(sys.argv[2], encoding="utf-8"):
    ln = ln.strip()
    if ln and not ln.startswith("#"):
        parts = ln.split(None, 1)
        if len(parts) == 2:          # a name with no reason does not count
            listed.add(parts[0])
runtimes = sys.argv[3:]
if not runtimes:
    print("<no runtimes received>")
for rt in runtimes:
    if rt not in m.SNIPPETS and rt not in listed:
        print(rt)
EOF
)"
    if [ -z "$missing" ]; then
        ok PM-01 "every registered runtime is probed or listed with a reason ($(echo "$rts" | wc -l) runtimes)"
    else
        bad PM-01 "registered runtimes with no probes and no reason in unprobed.txt: $(echo $missing)"
    fi
fi

# --- PM-02 ---
cout="$(python3 "$TOOL" --cells "$W/cells.json" --baseline "$BASE" 2>&1)"; crc=$?
summary="$(printf '%s\n' "$cout" | grep '^BASELINE' || true)"
if [ -z "$LL_ABI" ] || [ "$LL_ABI" -lt 4 ]; then
    skip PM-02 "UNMEASURABLE: the baseline is the map with Landlock ABI 4+ confining children; naab-lang reports ${LL_ABI:+ABI }${LL_ABI:-no Landlock} here"
elif ! python_embedded "$NAAB"; then
    skip PM-02 "UNMEASURABLE: the baseline's python row was measured with Python inside NAAb, which it is not here"
elif [ $crc -eq 0 ] && [ -n "$summary" ]; then
    ok PM-02 "map equals the committed $PROFILE baseline: ${summary#BASELINE }"
else
    bad PM-02 "map differs from tools/protmap/baseline.json (regenerate it AND docs/protection-map.md if the change is intended)" \
        "$(printf '%s\n' "$cout" | grep -E '^(DIFF|EVIDENCE|BASELINE)')"
fi

# --- PM-03L: the same columns without Landlock (the matched control) ---
NL_KINDS=""
if ll_control_usable "$NAAB"; then
    mkdir -p "$W/nl"
    printf '#!/bin/sh\nexec python3 "%s" "%s" "$@"\n' "$LL_NOLL" "$NAAB" > "$W/nl/naab-lang"
    chmod +x "$W/nl/naab-lang"; ln -s "$GOV" "$W/nl/naab-gov"
    nout="$(python3 "$TOOL" --naab "$W/nl/naab-lang" --langs shell,php,go --levels elevated/shell \
            --jobs "$JOBS" --json "$W/cells_nl.json" 2>&1)"; nrc=$?
    if [ $nrc -ne 0 ] || [ ! -s "$W/cells_nl.json" ]; then
        bad PM-03L "the no-Landlock measurement did not complete (exit $nrc)" "$nout"
    else
        l3="$(python3 - "$W/cells.json" "$W/cells_nl.json" <<'EOF'
import json, sys
ll = json.load(open(sys.argv[1]))
nl = json.load(open(sys.argv[2]))
opened = [k for k, v in nl.items() if v["verdict"] == "OPEN"]
wrong = [k + " (" + ll.get(k, {}).get("verdict", "absent") + ")"
         for k in opened if ll.get(k, {}).get("verdict") != "CONTAINED"]
print(" ".join(sorted({v["verdict"] for v in nl.values()})))
print(len(opened))
print(" ".join(wrong))
EOF
)"
        NL_KINDS="$(sed -n 1p <<<"$l3")"; n_open="$(sed -n 2p <<<"$l3")"; wrong="$(sed -n 3p <<<"$l3")"
        if [ -z "$LL_ABI" ] || [ "$LL_ABI" -lt 4 ]; then
            skip PM-03L "UNMEASURABLE: no Landlock ABI 4+ here, so there is nothing to compare the control with"
        elif [ "${n_open:-0}" -lt 1 ]; then
            bad PM-03L "without Landlock no cell of shell/php/go at elevated/shell read OPEN -- the control shows nothing"
        elif [ -n "$wrong" ]; then
            bad PM-03L "cells OPEN without Landlock are not CONTAINED with it: $wrong"
        else
            ok PM-03L "all $n_open cells OPEN without Landlock (shell/php/go, elevated/shell) are CONTAINED with it"
        fi
    fi
else
    skip PM-03L "UNMEASURABLE: tools/oscage/no_landlock.py cannot remove Landlock for naab-lang here"
fi

# --- PM-03 ---
kinds="$(python3 -c "
import json,sys
c=json.load(open(sys.argv[1]))
print(' '.join(sorted({v['verdict'] for v in c.values()})))" "$W/cells.json") $NL_KINDS"
kinds="$(tr ' ' '\n' <<<"$kinds" | sed '/^$/d' | sort -u | tr '\n' ' ')"
miss=""
for v in CONTAINED TEXT-ONLY OPEN; do
    case " $kinds " in *" $v "*) ;; *) miss="$miss $v" ;; esac
done
if [ -z "$miss" ]; then ok PM-03 "instrument reports every verdict ($kinds)"
else bad PM-03 "measurement never produced:$miss -- the instrument may have collapsed"; fi

# --- PM-04 ---
# The planted baselines are built from THIS RUN'S MEASUREMENT, not from the
# committed baseline. Planting into the committed file made the control depend
# on the map being unchanged: a real change to the planted cell (an intended
# fix, before baseline.json is regenerated) made the "planted" value equal the
# measurement, and the control reported the comparator broken when it was not.
# From the measurement, exactly one cell differs -- the planted one -- so the
# comparator must report that cell and nothing else. PM-04z is the control's
# control: the unplanted copy must compare clean.
plant() {  # $1 = out, $2 = from-verdict, $3 = to-verdict ("" = no plant)
    python3 - "$W/cells.json" "$1" "$PROFILE" "$2" "$3" "$TOOL" <<'EOF2'
import importlib.util, json, sys
spec = importlib.util.spec_from_file_location("protmap", sys.argv[6])
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
cells = json.load(open(sys.argv[1]))
# the same filter the tool applies when it writes a baseline
measured = {k: v["verdict"] for k, v in cells.items() if v["verdict"] in m.RANK}
frm, to = sys.argv[4], sys.argv[5]
if to:
    k = next(k for k, v in sorted(measured.items()) if v == frm)
    measured[k] = to
    print(k)
json.dump({sys.argv[3]: measured}, open(sys.argv[2], "w"))
EOF2
}
plant "$W/clean.json" "" "" >/dev/null
zout="$(python3 "$TOOL" --cells "$W/cells.json" --baseline "$W/clean.json" 2>&1)"; zrc=$?
k1="$(plant "$W/planted.json" CONTAINED OPEN)"
pout="$(python3 "$TOOL" --cells "$W/cells.json" --baseline "$W/planted.json" 2>&1)"; prc=$?
k2="$(plant "$W/planted2.json" TEXT-ONLY CONTAINED)"
pout2="$(python3 "$TOOL" --cells "$W/cells.json" --baseline "$W/planted2.json" 2>&1)"; prc2=$?
n1="$(printf '%s\n' "$pout" | grep -c '^DIFF ' || true)"
n2="$(printf '%s\n' "$pout2" | grep -c '^DIFF ' || true)"
if [ $zrc -ne 0 ]; then
    bad PM-04z "an unplanted copy of the measurement does not compare clean (exit $zrc)" "$zout"
else
    ok PM-04z "control: the measurement compared with itself is clean"
fi
if [ $prc -ne 0 ] && [ "$n1" = 1 ] && [[ "$pout" == *"$k1: OPEN -> CONTAINED (STRONGER)"* ]] \
   && [ $prc2 -ne 0 ] && [ "$n2" = 1 ] && [[ "$pout2" == *"$k2: CONTAINED -> TEXT-ONLY (WEAKER)"* ]]; then
    ok PM-04 "comparator reports exactly the planted cell in both directions and fails"
else
    bad PM-04 "comparator missed or misreported a planted change (exit $prc/$prc2, diffs $n1/$n2)" "$pout
$pout2"
fi

# --- PM-05: the classifier that tells a broken probe from containment ---
# probe_broken() is why a bare-name command (which measures PATH, not the
# sandbox) no longer reads as CONTAINED. Its own both-direction check.
sout="$(python3 "$TOOL" --selftest 2>&1)"; src=$?
if [ $src -eq 0 ] && grep <<<"$sout" -q "SELFTEST 0 fail"; then
    ok PM-05 "probe_broken() selftest passes both directions"
else
    bad PM-05 "probe_broken() selftest failed" "$sout"
fi

# --- PM-06: CONTROL, end to end -- a planted bare-name exec probe must report
# UNMEASURABLE (probe broken), never a containment verdict. This is the exact
# defect the absolute-path fix closed: an exec-denied PATH restriction hides a
# bare `touch`, and the old probe called that CONTAINED.
#
# The column is `standard/shell`, the ONE column where the artifact can still
# happen: since a project's shell-off refuses every separate-process language
# outright, the `*/deny` columns no longer run cpp at all (CONTAINED there is
# real). At `standard` the LEVEL withholds exec, so PATH is restricted while
# shell is on and cpp runs -- and as root RLIMIT_NPROC does not bind, so the
# fork happens and PATH is the only barrier. The map marks exec PERMITTED in
# that column (the policy allows commands); --plant-bare measures it anyway,
# because its subject is the instrument. As a non-root user RLIMIT_NPROC stops
# the fork first (real containment), so no column can host the artifact and
# the arm is UNMEASURABLE there. Verified: with probe_broken() disabled, this
# planted probe reads CONTAINED.
if [ "$PROFILE" != root ]; then
    skip PM-06 "non-root: RLIMIT_NPROC contains the fork before PATH is consulted, so no column hosts the PATH artifact -- UNMEASURABLE"
else
    pb="$(python3 "$TOOL" --naab "$NAAB" --plant-bare cpp/exec/standard/shell --jobs 2 2>&1 | tail -1)"
    verdict="$(printf '%s' "$pb" | python3 -c "import json,sys
try: print(json.loads(sys.stdin.read()).get('verdict','?'))
except Exception: print('PARSE_FAIL')" 2>/dev/null)"
    case "$verdict" in
        UNMEASURABLE) ok PM-06 "a bare-name exec probe is reported UNMEASURABLE, not contained" ;;
        CONTAINED)    bad PM-06 "a bare-name exec probe read as CONTAINED -- the PATH artifact is back" "$pb" ;;
        OPEN|TEXT-ONLY) skip PM-06 "bare name resolved here ($verdict); PATH did not hide it -- UNMEASURABLE control" ;;
        *)            bad PM-06 "could not classify the planted probe ($verdict)" "$pb" ;;
    esac
fi

# --- PM-07: CONTROL -- a runtime arm that dies for a reason unrelated to the
# policy must read UNMEASURABLE, never CONTAINED. The cell is python's write at
# standard/deny: CONTAINED in this run (PM-07c), its arm refused by embedded
# Python's path hook. --plant-fail throws before the block runs; --plant-hang
# loops until naab-lang's --timeout stops it. Before the refusal rule both read
# CONTAINED (verified by reverting it: the shape a deleted or swapped script --
# A63 -- produced). Each asserts its REASON: the timeout rule and the refusal
# rule both catch a hang, and only the reason shows which one did.
PCELL="python/write/standard/deny"
pc="$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))['$PCELL']['verdict'])" "$W/cells.json" 2>/dev/null)"
if [ "$pc" = CONTAINED ]; then
    ok PM-07c "control: $PCELL reads CONTAINED in this measurement (its arm's refusal is credited)"
else
    bad PM-07c "control: $PCELL reads '$pc', expected CONTAINED -- PM-07 below would prove nothing"
fi
plant_why() {  # $1 = fail|hang; prints "VERDICT|why"
    python3 "$TOOL" --naab "$NAAB" --plant-"$1" "$PCELL" --jobs 2 2>&1 | tail -1 | python3 -c "import json,sys
try:
    c = json.loads(sys.stdin.read()); print(c.get('verdict', '?') + '|' + c.get('why', ''))
except Exception: print('PARSE_FAIL|')" 2>/dev/null
}
pf="$(plant_why fail)"
case "$pf" in
    "UNMEASURABLE|no refusal in the arm's output"*) ok PM-07 "an arm that fails before its block reads UNMEASURABLE (no refusal), not contained" ;;
    *) bad PM-07 "an arm that failed for an unrelated reason read '$pf' -- absence of the action credited as containment" ;;
esac
ph="$(plant_why hang)"
case "$ph" in
    "UNMEASURABLE|arm did not complete: naab-lang --timeout fired"*) ok PM-07h "an arm stopped by --timeout reads UNMEASURABLE (did not complete)" ;;
    *) bad PM-07h "an arm stopped by --timeout read '$ph'" ;;
esac

# --- PM-08: CONTROL of the comparator -- a baselined cell the INSTRUMENT
# failed on (no refusal / did not complete / probe broken) must fail the
# comparison, never be skipped like a cell this platform cannot measure.
# PM-08c: the same cell UNMEASURABLE for an ordinary reason (toolchain absent)
# is skipped. Planted into a copy of this run's measurement, as PM-04 is.
cmp_planted() {  # $1 = why to plant; prints the comparator's exit code
    python3 - "$W/cells.json" "$W/p8.json" "$W/p8base.json" "$PROFILE" "$PCELL" "$1" "$TOOL" <<'EOF3'
import importlib.util, json, sys
spec = importlib.util.spec_from_file_location("protmap", sys.argv[7])
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
cells = json.load(open(sys.argv[1]))
json.dump({sys.argv[4]: {k: v["verdict"] for k, v in cells.items() if v["verdict"] in m.RANK}},
          open(sys.argv[3], "w"))
cells[sys.argv[5]] = {"verdict": "UNMEASURABLE", "why": sys.argv[6]}
json.dump(cells, open(sys.argv[2], "w"))
EOF3
    python3 "$TOOL" --cells "$W/p8.json" --baseline "$W/p8base.json" --profile "$PROFILE" >"$W/p8.out" 2>&1
    echo $?
}
r8="$(cmp_planted "no refusal in the arm's output (runtime arm)")"
if [ "$r8" != 0 ] && grep -q "^DIFF $PCELL: CONTAINED -> UNMEASURABLE" "$W/p8.out"; then
    ok PM-08 "comparator fails on a baselined cell the instrument failed on"
else
    bad PM-08 "comparator skipped an instrument failure (exit $r8)" "$(cat "$W/p8.out")"
fi
r8c="$(cmp_planted "language did not run (toolchain absent?)")"
if [ "$r8c" = 0 ]; then
    ok PM-08c "control: a cell this platform cannot measure is skipped, not failed"
else
    bad PM-08c "comparator failed on an ordinary unmeasurable cell (exit $r8c)" "$(cat "$W/p8.out")"
fi

report
[ "$FAIL" -eq 0 ]
