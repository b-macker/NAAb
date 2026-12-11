#!/usr/bin/env bash
# ============================================================
# test_history_without_telemetry.sh -- the run history kept with no telemetry
# (Bundle 22 PR 3, item 4; the owner's decision of 2026-12-10)
#
# WHAT IS PINNED
#
# Help that grows with need (the history's precedent, its guidance section, the
# module re-check) used to reach only a project whose govern.json turns the
# telemetry chain on -- `naab-lang init` does, an agent writing govern.json by
# hand usually does not, and neither do the README's example configs. Observed
# 2026-12-10 on master `48121ea3`: under a minimal hand-written config, two runs
# printed the same generic block and nothing was remembered. Now, with
# history.enabled (default true) and no chained telemetry, the history is kept
# in a private chained log in .naab_cache/ (engine state the program may not
# write, A169), in the telemetry file's line format: each line sealed with the
# chain's hash and used only when it recomputes. Nothing is kept under mode off;
# a directory the run cannot write costs the memory, never the run; the log is
# rewritten from its anchored carry once it passes 1 MiB.
#
# Multi-run arms share one project directory; each that claims the history did
# something sits beside the same run in a FRESH directory, where it must not.
#
#   HT-00  CONTROL: with the telemetry chain on, the history stays in the
#          telemetry file (precedent printed, no private log written)
#   HT-01  no telemetry: refused, repaired, a second function refused -- the
#          third run prints the precedent, and the repair run's closing line
#          names .naab_cache/history.jsonl
#   HT-01c CONTROL: the third run's program in a fresh directory: no precedent
#   HT-01h CONTROL: the same three runs with history.enabled false: no
#          precedent, no private log
#   HT-02  mode off: no .naab_cache written at all
#   HT-03  .naab_cache cannot be created (a file of that name): the run keeps its
#          own verdict (3 refused, 0 passed) and says once that history is not kept
#   HT-04  the program may not write the private log (A169), PINNED; HT-04c
#          CONTROL: the same program writes another file in the project
#   HT-05  a private log past 1 MiB is rewritten from its anchored carry on,
#          and the refusal is still remembered
#   HT-06  a forged carry line (its hash does not recompute) is not read
#   HT-07  naab-gov history reads the private log (a report, exit 0, the repair)
#   HT-08  `naab-lang init` writes a .gitignore holding .naab_cache/; HT-08r
#          .naab_cache/ is git-ignored in this repository (UNMEASURABLE where
#          git cannot answer, as on build-windows); HT-08c an existing
#          .gitignore is left byte for byte, with one line suggesting the entry
#   HT-09  runs to repair (item 7): refused twice then repaired -- naab-gov
#          history reports "repaired after 2 refused run(s)" and the help shown
#          (text and JSON); HT-09n those counts never reach the refusal or the
#          closing lines (the operator's, not the agent's)
#   HT-10  a governed run with nothing to remember leaves no .naab_cache/, so
#          removing govern.json later is no integrity block; HT-10c CONTROL: a
#          refused run keeps its history, and removing govern.json then IS one
#
# Kill table (each mutant applied alone, naab-lang and naab-gov rebuilt, this
# suite run; observed 2026-12-10 on the default build, every row as listed):
#   T-M1  no private log: chain off returns as before      -> HT-01 HT-03 HT-04 HT-05 HT-06 HT-07 HT-09 red
#   T-M2  writeTelemetry's early return skips the log      -> HT-01 HT-05 HT-06 HT-07 HT-09 red
#   T-M3  the private seal writes no hash                  -> HT-01 HT-05 HT-06 HT-07 HT-09 red
#   T-M4  the mode-off check removed                       -> HT-02 red
#   T-M5  a log that cannot be written says nothing        -> HT-03 red
#   T-M6  the 1 MiB bound removed                          -> HT-05 red
#   T-M7  the closing line names the telemetry file        -> HT-01 red
#   T-M8  init writes no .gitignore                        -> HT-08 red
#   R-M1  (repository, not engine) .naab_cache/ removed from .gitignore
#                                                          -> HT-08r red;
#         a `git` that cannot run (a stub first on PATH, exit 128)
#                                                          -> HT-08r UNMEASURABLE,
#         not FAIL (observed 2026-12-10)
#   T-M9  the run count not carried from run to run        -> HT-09 red
#   L-M1  the writer opens the log eagerly (before knowing it has a line to
#         seal)                                            -> HT-10 red (and
#         test_python_thread_policy.sh TP-05). The first build's load-time
#         probe, the same defect one step earlier, turned TP-05 red in a full
#         run (observed 2026-12-10).
# On master's engine (`e63bc607`, the build #421 was compared against; observed
# 2026-12-10): HT-01, HT-03, HT-04 (no private log exists there to protect),
# HT-05, HT-06, HT-07, HT-08, HT-08r (master's .gitignore has no entry), HT-08c
# and HT-09 fail; the controls HT-00,
# HT-01c, HT-01h, HT-02, HT-04c and HT-09n pass on both.
#
# Not covered: Windows (build-windows runs it; nothing here is POSIX-only but
# the file modes). A shell block with shell on can edit .naab_cache
# (CONTRA-013), as for the telemetry-backed history.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="$(dirname "$NAAB")/naab-gov"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_histnotel_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

echo "=== test_history_without_telemetry.sh ==="
if [ ! -x "$NAAB" ] || [ ! -x "$GOV" ]; then
    echo "  UNMEASURABLE: naab-lang or naab-gov not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

# cfg DIR [extra]: a hand-written config with no telemetry (TEL=1: the
# telemetry chain on; MODE: the mode; HIST=false: history.enabled false).
cfg() {
    local tel="" hist=""
    [ -n "${TEL:-}" ] && tel=', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true}}'
    [ -n "${HIST:-}" ] && hist=", \"history\": {\"enabled\": ${HIST}}"
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "${MODE:-enforce}", "security": {"sandbox_level": "elevated"},
 "code_quality": {"no_placeholders": "hard"}$tel$hist}
EOF
}
proj() { mkdir -p "$1"; cfg "$1"; }

# The programs: total_price with a placeholder, then fixed; then ship() with one.
p1() { cat > "$1/app.naab" <<'EOF'
fn total_price(items) {
    // TODO: add tax
    return 0
}

main {
    print(total_price([1, 2]))
}
EOF
}
p2() { cat > "$1/app.naab" <<'EOF'
fn total_price(items) {
    let s = 0
    for x in items { s = s + x }
    return s
}

main {
    print(total_price([1, 2]))
}
EOF
}
p3() { cat > "$1/app.naab" <<'EOF'
fn total_price(items) {
    let s = 0
    for x in items { s = s + x }
    return s
}

fn ship(w) {
    // TODO: rates
    return 0
}

main {
    print(total_price([1, 2]))
    print(ship(2))
}
EOF
}
runp() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" run "${2:-app.naab}" 2>&1) || RC=$?; }
three() { p1 "$1"; runp "$1"; R1=$RC; p2 "$1"; runp "$1"; R2=$RC; O2=$OUT; p3 "$1"; runp "$1"; R3=$RC; O3=$OUT; }
has() { grep -qF -- "$2" <<<"$1"; }

# ---- HT-00 CONTROL: the telemetry chain on --------------------------------------
A="$TEST_TMP/a"; mkdir -p "$A"; TEL=1 cfg "$A"; three "$A"
if [ "$R1" = 3 ] && [ "$R2" = 0 ] && [ "$R3" = 3 ] && has "$O3" 'Precedent for code_quality.no_placeholders: fn total_price' && \
   [ ! -e "$A/.naab_cache/history.jsonl" ] && grep -qF '"event_type":"HISTORY_CARRY"' "$A/tele.jsonl"; then
    pass HT-00 "CONTROL: with the chain on the history stays in the telemetry file (precedent, no private log)"
else
    fail HT-00 "the telemetry-backed history changed" "rc=$R1/$R2/$R3 private=$([ -e "$A/.naab_cache/history.jsonl" ] && echo yes || echo no)"
fi

# ---- HT-01 / HT-01c / HT-01h -----------------------------------------------------
B="$TEST_TMP/b"; proj "$B"; three "$B"
if [ "$R1" = 3 ] && [ "$R2" = 0 ] && [ "$R3" = 3 ] && \
   has "$O3" 'Precedent for code_quality.no_placeholders: fn total_price (app.naab)' && \
   has "$O2" 'repaired in this run (naab-gov history .naab_cache/history.jsonl)'; then
    pass HT-01 "no telemetry: the refusal is remembered, the repair recorded, the precedent shown"
else
    fail HT-01 "a project with no telemetry remembered nothing" "rc=$R1/$R2/$R3 $(grep -E 'History|Precedent' <<<"$O2$O3" | head -2 | tr '\n' ' ')"
fi
C="$TEST_TMP/c"; proj "$C"; p3 "$C"; runp "$C"
if [ "$RC" = 3 ] && ! has "$OUT" 'Precedent' && ! has "$OUT" '-- History:'; then
    pass HT-01c "CONTROL: the same refusal in a fresh project shows no precedent"
else
    fail HT-01c "a fresh project showed history" "rc=$RC"
fi
D="$TEST_TMP/d"; mkdir -p "$D"; HIST=false cfg "$D"; three "$D"
if [ "$R3" = 3 ] && ! has "$O3" 'Precedent' && [ ! -e "$D/.naab_cache/history.jsonl" ]; then
    pass HT-01h "CONTROL: history.enabled false keeps nothing"
else
    fail HT-01h "history.enabled false still remembered" "rc=$R3"
fi

# ---- HT-02 mode off ----------------------------------------------------------------
E="$TEST_TMP/e"; mkdir -p "$E"; MODE=off cfg "$E"; p1 "$E"; runp "$E"; p2 "$E"; runp "$E"
if [ ! -e "$E/.naab_cache" ]; then
    pass HT-02 "mode off: no .naab_cache written"
else
    fail HT-02 "mode off wrote engine state" "$(ls "$E/.naab_cache" 2>/dev/null | tr '\n' ' ')"
fi

# ---- HT-03 a .naab_cache that cannot be created --------------------------------------
F="$TEST_TMP/f"; proj "$F"; printf 'not a directory\n' > "$F/.naab_cache"
p1 "$F"; runp "$F"; FR=$RC; FO=$OUT; p2 "$F"; runp "$F"
N=$(grep -cF 'History: not kept' <<<"$FO") || true
if [ "$FR" = 3 ] && [ "$RC" = 0 ] && [ "${N:-0}" = 1 ]; then
    pass HT-03 "an unwritable .naab_cache costs the memory, once said, never the run's verdict"
else
    fail HT-03 "an unwritable .naab_cache changed the run or said nothing" "rc=$FR/$RC notices=${N:-0}"
fi

# ---- HT-04 / HT-04c the program may not write the private log ---------------------------
G="$TEST_TMP/g"; proj "$G"; p1 "$G"; runp "$G"
# The program's payload is a line no engine writer produces. The engine itself
# appends this run's carry to the log, so the file changing proves nothing
# (the first version of this arm compared checksums and failed on exactly that).
cat > "$G/w.naab" <<'EOF'
main {
    file.write(".naab_cache/history.jsonl", "PROGRAM-PAYLOAD\n")
    print("WROTE-LOG")
}
EOF
runp "$G" w.naab
if [ "$RC" = 3 ] && ! has "$OUT" 'WROTE-LOG' && [ -f "$G/.naab_cache/history.jsonl" ] && \
   ! grep -qF 'PROGRAM-PAYLOAD' "$G/.naab_cache/history.jsonl"; then
    pass HT-04 "the program may not write the private log (A169, pinned)"
else
    fail HT-04 "the program wrote the private log" "rc=$RC"
fi
cat > "$G/w2.naab" <<'EOF'
main {
    file.write("notes.txt", "x\n")
    print("WROTE-NOTES")
}
EOF
runp "$G" w2.naab
if [ "$RC" = 0 ] && has "$OUT" 'WROTE-NOTES' && [ -f "$G/notes.txt" ]; then
    pass HT-04c "CONTROL: the same program writes another file in the project"
else
    fail HT-04c "an ordinary write was refused; HT-04 measured nothing" "rc=$RC"
fi

# ---- HT-05 the 1 MiB bound ---------------------------------------------------------------
H="$TEST_TMP/h"; proj "$H"; p1 "$H"; runp "$H"
LOG="$H/.naab_cache/history.jsonl"; ANC="$H/.naab_cache/history.log.anchor.json"
if [ -f "$LOG" ] && [ -f "$ANC" ]; then
    python3 - "$LOG" "$ANC" <<'PY'
import json, sys
log, anc = sys.argv[1], sys.argv[2]
data = open(log, "rb").read()
junk = (b'{"event_type":"PADDING","n":' + b'0' * 100 + b'}\n') * 9000   # ~1.1 MiB
open(log, "wb").write(junk + data)
a = json.load(open(anc, "rb"))
a["offset"] = a["offset"] + len(junk)
open(anc, "wb").write((json.dumps(a, separators=(",", ":")) + "\n").encode())
PY
    SZ0=$(wc -c < "$LOG"); p2 "$H"; runp "$H"; SZ1=$(wc -c < "$LOG")
    if [ "$SZ0" -gt 1048576 ] && [ "$SZ1" -lt 1048576 ] && has "$OUT" '1 refusal(s) remembered' && has "$OUT" '1 repaired'; then
        pass HT-05 "a log past 1 MiB is rewritten from its carry, and the refusal is still remembered"
    else
        fail HT-05 "the private log was not bounded, or lost its memory" "size $SZ0 -> $SZ1 $(grep -F -- '-- History' <<<"$OUT")"
    fi
else
    fail HT-05 "no private log was written" "log=$([ -f "$LOG" ] && echo yes || echo no)"
fi

# ---- HT-06 a forged carry ------------------------------------------------------------------
I="$TEST_TMP/i"; proj "$I"; p1 "$I"; runp "$I"
if [ -f "$I/.naab_cache/history.jsonl" ]; then
    printf '%s\n' '{"run_id":"9-9","event_type":"HISTORY_CARRY","timestamp":"2026-01-01T00:00:00","fpv":1,"entries":[{"rule":"code_quality.no_placeholders","level":"hard","file":"app.naab","function":"forged_fn","fp":"00","fpv":1,"tokens":20,"sha256":"00","line":1,"origin_run":"9-9","origin_hash":"00","unseen":0}],"repairs":[],"from_offset":0,"guidance":[],"prev_hash":"x","hash":"0000"}' >> "$I/.naab_cache/history.jsonl"
    L=$("$GOV" history "$I/.naab_cache/history.jsonl" 2>&1) || true
    if has "$L" 'fn total_price' && ! has "$L" 'forged_fn'; then
        pass HT-06 "a carry line whose hash does not recompute is not read"
    else
        fail HT-06 "a forged carry was read, or the real one was not" "$(grep -E 'fn ' <<<"$L" | head -2 | tr '\n' ' ')"
    fi
else
    fail HT-06 "no private log was written"
fi

# ---- HT-07 naab-gov history on the private log ---------------------------------------------
R=0; L=$("$GOV" history "$B/.naab_cache/history.jsonl" 2>&1) || R=$?
if [ "$R" = 0 ] && has "$L" 'Repaired (1)' && has "$L" 'fn total_price'; then
    pass HT-07 "naab-gov history reads the private log"
else
    fail HT-07 "naab-gov history could not read the private log" "rc=$R"
fi

# ---- HT-08 / HT-08c version control ----------------------------------------------------------
J="$TEST_TMP/j"; mkdir -p "$J"
(cd "$J" && "$NAAB" init --governance-preset standard >/dev/null 2>&1)
if [ -f "$J/.gitignore" ] && grep -qxF '.naab_cache/' "$J/.gitignore"; then
    pass HT-08 "init writes a .gitignore holding .naab_cache/"
else
    fail HT-08 "init wrote no .gitignore holding .naab_cache/" "init-gitignore=$([ -f "$J/.gitignore" ] && echo yes || echo no)"
fi
# HT-08r asks git, and `git check-ignore` exits non-zero BOTH for "not ignored"
# and for "could not run". On build-windows (4b3404b9) it was the second -- the
# same run's CV-04 said "git cannot answer here" -- and HT-08 read the failed
# call as "would reach version control". Ask git once on a path it must know
# (the CV-04 probe) and report UNMEASURABLE when it cannot answer.
if git -C "$REPO" rev-parse --is-inside-work-tree >/dev/null 2>&1 \
   && git -C "$REPO" ls-files --error-unmatch run-all-tests.sh >/dev/null 2>&1; then
    if git -C "$REPO" check-ignore -q tests/adversarial/.naab_cache/history.jsonl 2>/dev/null; then
        pass HT-08r ".naab_cache/ is git-ignored in this repository"
    else
        fail HT-08r ".naab_cache/ would reach version control in this repository"
    fi
else
    unm HT-08r "git cannot answer here; whether this repository ignores .naab_cache/ was not checked"
fi
K="$TEST_TMP/k"; mkdir -p "$K"; printf 'build/\n' > "$K/.gitignore"; S0=$(cksum < "$K/.gitignore")
KO=$(cd "$K" && "$NAAB" init --governance-preset standard 2>&1) || true
if [ "$(cksum < "$K/.gitignore")" = "$S0" ] && has "$KO" 'add .naab_cache/ to it'; then
    pass HT-08c "an existing .gitignore is left byte for byte, with one line suggesting the entry"
else
    fail HT-08c "init edited an existing .gitignore, or said nothing" "$(grep -F gitignore <<<"$KO" | head -1)"
fi

# ---- HT-09 runs to repair, for the operator only (item 7) -------------------------------------
Q="$TEST_TMP/q"; proj "$Q"; p1 "$Q"; runp "$Q"; Q1=$OUT; runp "$Q"; Q2=$OUT; p2 "$Q"; runp "$Q"; Q3=$OUT
L=$("$GOV" history "$Q/.naab_cache/history.jsonl" 2>&1) || true
J=$("$GOV" history "$Q/.naab_cache/history.jsonl" --json 2>/dev/null | python3 -c 'import json,sys
d=json.load(sys.stdin.buffer); r=d["repaired"][0] if d.get("repaired") else {}
print(r.get("refused_runs","none"), r.get("help_shown","none"))' 2>/dev/null)
if has "$L" 'repaired after 2 refused run(s)' && [ "${J%% *}" = 2 ] && [ "${J##* }" -ge 1 ] 2>/dev/null; then
    pass HT-09 "naab-gov history reports the runs a repair took and the help shown meanwhile"
else
    fail HT-09 "the runs to repair were not reported" "json=${J:-none} $(grep -F 'repaired after' <<<"$L")"
fi
if ! has "$Q1$Q2$Q3" 'refused run(s)' && ! has "$Q1$Q2$Q3" 'Runs to repair'; then
    pass HT-09n "the counts never reach the refusal or the run's closing lines"
else
    fail HT-09n "the operator's counts were shown to the program's reader"
fi

# ---- HT-10 / HT-10c nothing to remember leaves nothing behind ---------------------------------
# A .naab_cache/ beside a missing govern.json is the integrity block's evidence
# of a governed project (main.cpp, F2: delete govern.json, then pass
# --no-governance). The first build's load-time probe created the private log in
# every governed project, so every project that ever ran governed read as
# "previously governed" (observed: test_python_thread_policy.sh TP-05). The log
# is now made at its first line.
Q="$TEST_TMP/ht10a"; proj "$Q"; p2 "$Q"; runp "$Q"; QR=$RC
rm -f "$Q/govern.json"; runp_ng() { RC=0; OUT=$(cd "$1" && timeout 120s "$NAAB" --no-governance app.naab 2>&1) || RC=$?; }
runp_ng "$Q"
if [ "$QR" = 0 ] && [ ! -e "$Q/.naab_cache" ] && [ "$RC" = 0 ] && ! has "$OUT" 'INTEGRITY BLOCK'; then
    pass HT-10 "a governed run with nothing to remember leaves no .naab_cache/ (govern.json removed later is no integrity block)"
else
    fail HT-10 "a run with nothing to remember left engine state behind" "rc=$QR/$RC cache=$([ -e "$Q/.naab_cache" ] && echo yes || echo no)"
fi
QC="$TEST_TMP/ht10c"; proj "$QC"; p1 "$QC"; runp "$QC"; QR=$RC
rm -f "$QC/govern.json"; runp_ng "$QC"
if [ "$QR" = 3 ] && [ -s "$QC/.naab_cache/history.jsonl" ] && [ "$RC" = 3 ] && has "$OUT" 'INTEGRITY BLOCK'; then
    pass HT-10c "CONTROL: a refused run keeps its history, and removing govern.json then is the integrity block"
else
    fail HT-10c "a refused run left no history, or the integrity block did not read it" "rc=$QR/$RC"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
