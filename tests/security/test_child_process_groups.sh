#!/usr/bin/env bash
# ============================================================
# test_child_process_groups.sh -- what a block's limit or a signal to
# naab-lang stops, it stops whole (Bundle 24 PR 5, A251, A252's signal case;
# decisions 5 and 28-30 in docs/plan-os-confinement.md)
#
# THE DEFECT: a block's time limit (--timeout, limits.timeout.per_block, an
# executor's own timeout) and SIGINT/SIGTERM/SIGHUP to naab-lang stopped at
# most the program's DIRECT child. A command that child had started ran on and
# finished its work after the limit had refused the block (A251), or after
# naab-lang had died (A252). SIGINT stopped nothing at all: CPython's handler,
# installed at startup, caught it (decision 28). Observed on 21ee00bd.
#
# THE OBSERVABLE: a grandchild that writes a marker 3 s after it starts. Every
# "stopped" arm reads the marker 4.5 s after naab-lang ended, so a command that
# finishes late is seen; PG-00 is the left-alone control that the same
# grandchild writes it when nothing stops it.
#
# ARMS
#   PG-00   control: left alone, the grandchild writes its marker
#   PG-01   --timeout during a persistent <<sh>> block: no marker, ever
#   PG-02   limits.timeout.per_block (HARD, exit 3): no marker, ever
#   PG-03   --timeout during process.run (the one-shot spawn): no marker;
#           PG-03p the same through a PHP exec() (UNMEASURABLE without php)
#   PG-04   SIGINT during a block: naab-lang dies of SIGINT, no marker
#   PG-05   SIGTERM, the same;  PG-06  SIGHUP, the same
#   PG-07   SIGINT ends a pure NAAb loop (decision 28: it ran on before)
#   PG-08   SIGINT ignored when naab-lang starts (a background job) stays
#           ignored: the run finishes; PG-04 is its control
#   PG-09   PINNED (decision 30, A252 open): a background job a block leaves
#           at a normal exit keeps running and writes its marker; PG-09r the
#           same for a process.run child, which is reaped while the job runs
#   PG-10   decision 29: through `naab-lang mcp`, the same background job is
#           removed with the worker's group (the server's kill); PG-10c the
#           worker's synchronous write lands (writes work there)
#   PG-11   Review 5: under a pty in the foreground, a child that reads the
#           terminal gets its input (it stays in naab-lang's group); PG-11c the
#           probe's stdin is the terminal
#   PG-12   outside a terminal, a block's shell and a process.run child each
#           lead a process group of their own
#   PG-13   each child starts with SIGINT/SIGTERM/SIGHUP unblocked (Spawn
#           blocks them across fork(); exec keeps the mask)
#   PG-14   a process.run child and a block's shell start with SIGPIPE and
#           SIGXFSZ at their defaults (A277; CPython ignores both at startup)
#   PG-14c  naab-lang started with SIGPIPE ignored: it stays so in the
#           child, while SIGXFSZ gets its default
#   PG-14w  CONTROL: the start wrapper PG-14/PG-15 use gives naab-lang both
#           signals at their defaults even when it is itself started with
#           SIGPIPE ignored (and the probe sees an ignore without it)
#   PG-15   an operator hook's child, the same
#   PG-16   a child of an MCP worker, the same (the server ignores SIGPIPE)
#
# KILL TABLE (observed 2026-12-06, root, Landlock ABI 7, each mutant built and
# this suite run once from a worktree at 9a71392e; G1-G9 gave the same table
# on two runs, the first before the .started markers; the baseline 17/17,
# 18/18 with PG-13):
#   G1 Spawn never takes a group of its own   -> PG-01 PG-02 PG-03 PG-03p
#                                                PG-04 PG-05 PG-06 PG-12
#   G2 killAndReap() kills the child, not its group
#                                             -> PG-01 PG-02 PG-03 PG-03p
#   G3 `naab-lang run` installs no handlers   -> PG-04 PG-05 PG-06 PG-07
#   G4 a handler over an inherited SIG_IGN    -> PG-08
#   G5 runWorker() passes no --server-worker  -> PG-10
#   G6 no terminal-foreground check           -> PG-11
#   G7 pollChild() kills a reaped child's group (not decision 30)
#                                             -> PG-09r
#   G8 the handler does not re-raise          -> PG-04 PG-05 PG-06 PG-07
#   G9 a group is reserved, never registered  -> PG-04 PG-05 PG-06
#   G10 inChild() does not restore the mask   -> PG-13   (one run, with PG-13)
#   G11 restoreStartupSignals() does nothing  -> PG-14 PG-14c PG-15 PG-16
#       (observed 2026-12-07, one run, the suite started with SIGPIPE ignored
#       as GitHub's runners start it; PG-14c through SIGXFSZ, left ignored;
#       the PG-14w control stays green)
# Not killed by any arm: signals blocked across fork() (a race no arm can
# time), and inChild()'s reset of the handled signals to their defaults (exec
# resets a caught signal anyway; it matters only between fork and exec).
# PG-09 kills no mutant: the persistent child is not reaped at a normal exit,
# so G7 does not reach it -- PG-09r is G7's arm. Driver: a scratch script that
# applies each mutant as a text replacement and reverts it; not shipped.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$SCRIPT_DIR/../.."
NAAB="${NAAB_OVERRIDE:-$REPO/build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
PROBE="$SCRIPT_DIR/child_groups_probe.py"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

if [ "$(uname -s)" != "Linux" ]; then
    echo "  UNMEASURABLE [PG-*] process groups here are measured on Linux (/proc, setsid, script)"
    echo "Results: 0 passed, 0 failed, 1 unmeasurable"; exit 0
fi
[ -x "$NAAB" ] || { echo "  FAIL [PG-pre] naab-lang not built at $NAAB"; exit 1; }

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_pgroups_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT
D="$W/p"; mkdir -p "$D/out"
cat > "$D/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce",
 "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}}}
EOF
has()  { grep -qF -- "$1" <<<"$OUT"; }
mark() { [ -e "$D/out/$1" ]; }
# late NAME: a grandchild that writes out/NAME.started at once and out/NAME
# 3 s later. A "stopped" arm requires the first (the work began) and not the
# second, so a naab-lang that never reached the block cannot pass it.
late() { printf "sh -c 'touch out/%s.started; sleep 3; touch out/%s'" "$1" "$1"; }
began() { [ -e "$D/out/$1.started" ]; }
shblock() {  # FILE NAME: a persistent <<sh>> block that waits for late NAME
    cat > "$D/$1" <<EOF
main {
  let r = <<sh
$(late "$2")
echo done-$2
>>
  print("R=" + r)
}
EOF
}
run() { OUT=$(cd "$D" && timeout 60 "$NAAB" "$@" 2>&1); RC=$?; }

echo "=== a block's limit stops what the block started (A251) ==="
shblock pg00.naab pg00
run pg00.naab
if [ "$RC" -eq 0 ] && has "R=done-pg00" && mark pg00; then ok "PG-00" "CONTROL: left alone, the grandchild writes its marker"
else bad "PG-00" "CONTROL: the probe's grandchild did not write its marker (rc=$RC)" "$OUT"; fi

shblock pg01.naab pg01
run --timeout 2 pg01.naab
RC1=$RC; sleep 4.5
if [ "$RC1" -ne 0 ] && began pg01 && ! mark pg01; then ok "PG-01" "--timeout during a <<sh>> block: what the block started is stopped too (rc=$RC1)"
else bad "PG-01" "--timeout: the grandchild did not start, or finished its work after the run (rc=$RC1, started=$(began pg01 && echo yes || echo no), marker=$(mark pg01 && echo yes || echo no))" "$OUT"; fi

mkdir -p "$D/pb/out"
sed 's/"mode": "enforce",/"mode": "enforce", "limits": {"timeout": {"per_block": 1}},/' "$D/govern.json" > "$D/pb/govern.json"
shblock pb/pg02.naab pg02
OUT=$(cd "$D/pb" && timeout 60 "$NAAB" pg02.naab 2>&1); RC=$?
sleep 4.5
if [ "$RC" -eq 3 ] && has "limits.timeout.per_block" && [ -e "$D/pb/out/pg02.started" ] && [ ! -e "$D/pb/out/pg02" ]; then
    ok "PG-02" "per_block refuses the block (exit 3) and what it started is stopped"
else bad "PG-02" "per_block: not refused, or the grandchild finished afterwards (rc=$RC)" "$OUT"; fi

cat > "$D/pg03.naab" <<'EOF'
use process
main {
  let r = process.run("/bin/sh", ["-c", "sh -c 'touch out/pg03.started; sleep 3; touch out/pg03'; echo done"])
  print("RC=" + string(r["exit_code"]))
}
EOF
run --timeout 2 pg03.naab
RC3=$RC; sleep 4.5
if [ "$RC3" -ne 0 ] && began pg03 && ! mark pg03; then ok "PG-03" "--timeout during process.run: the one-shot child's own child is stopped too (rc=$RC3)"
else bad "PG-03" "--timeout: process.run's grandchild did not start, or finished after the run (rc=$RC3, started=$(began pg03 && echo yes || echo no))" "$OUT"; fi
if command -v php >/dev/null 2>&1; then
    cat > "$D/pg03p.naab" <<'EOF'
main {
  let r = <<php
exec("touch out/pg03p.started; sleep 3; touch out/pg03p");
echo "done";
>>
  print("R=" + r)
}
EOF
    run --timeout 2 pg03p.naab
    RCP=$RC; sleep 4.5
    if [ "$RCP" -ne 0 ] && began pg03p && ! mark pg03p; then ok "PG-03p" "--timeout during a PHP exec(): the command it started is stopped too"
    else bad "PG-03p" "--timeout: the PHP block's command did not start, or finished after the run (rc=$RCP, started=$(began pg03p && echo yes || echo no))" "$OUT"; fi
else unm "PG-03p" "php is not installed"; fi

echo "=== a signal to naab-lang stops what its children started (decisions 5, 28) ==="
for s in INT TERM HUP; do
    case "$s" in INT) arm=PG-04; n=2 ;; TERM) arm=PG-05; n=15 ;; HUP) arm=PG-06; n=1 ;; esac
    shblock "sig$s.naab" "sig$s"
    OUT=$(python3 "$PROBE" signal "$NAAB" "$D" "sig$s.naab" "SIG$s" 0.3 "out/sig$s.started" 2>&1)
    sleep 4.5
    if has "RC=-$n " && began "sig$s" && ! mark "sig$s"; then ok "$arm" "SIG$s during a block: naab-lang dies of it, and what the block started dies too"
    else bad "$arm" "SIG$s: naab-lang did not die of it, the grandchild did not start, or it finished afterwards (started=$(began "sig$s" && echo yes || echo no), marker=$(mark "sig$s" && echo yes || echo no))" "$OUT"; fi
done

cat > "$D/loop.naab" <<'EOF'
use file
main {
  file.write("out/loop.started", "x")
  let i = 0
  while i < 300000000 { i = i + 1 }
  print("LOOP-END")
}
EOF
OUT=$(python3 "$PROBE" signal "$NAAB" "$D" loop.naab SIGINT 0.5 out/loop.started 2>&1)
if has "RC=-2 " && began loop && ! has "LOOP-END"; then ok "PG-07" "SIGINT ends a pure NAAb loop (decision 28)"
else bad "PG-07" "SIGINT did not end the run" "$OUT"; fi

cat > "$D/ign.naab" <<'EOF'
main {
  let r = <<sh
sleep 2
echo ign-done
>>
  print("R=" + r)
}
EOF
OUT=$(python3 "$PROBE" signal "$NAAB" "$D" ign.naab SIGINT 0.7 ignore 2>&1)
if has "RC=0 " && has "R=ign-done"; then ok "PG-08" "SIGINT ignored at startup (a background job) stays ignored: the run finishes"
else bad "PG-08" "an inherited SIG_IGN for SIGINT was overridden" "$OUT"; fi

echo "=== what a finished child leaves, and workers (decisions 29, 30) ==="
cat > "$D/bg.naab" <<'EOF'
main {
  let r = <<sh
( sleep 2; touch out/pg09 ) > /dev/null 2>&1 &
echo started
>>
  print("R=" + r)
}
EOF
run bg.naab
RC9=$RC; sleep 3.5
if [ "$RC9" -eq 0 ] && has "R=started" && mark pg09; then
    ok "PG-09" "PINNED (decision 30, A252 open): a background job a block leaves at a normal exit keeps running"
else bad "PG-09" "the background job did not run on after a normal exit (rc=$RC9)" "$OUT"; fi
# The one-shot spawn REAPS its child while the job it left still runs: the
# group leaves the registry and is not killed (decision 30).
cat > "$D/bgr.naab" <<'EOF'
use process
main {
  let r = process.run("/bin/sh", ["-c", "( sleep 2; touch out/pg09r ) > /dev/null 2>&1 & echo started"])
  print("R=" + r["stdout"])
}
EOF
run bgr.naab
RC9=$RC; sleep 3.5
if [ "$RC9" -eq 0 ] && has "R=started" && mark pg09r; then
    ok "PG-09r" "PINNED (decision 30): a job a process.run child left keeps running after that child is reaped"
else bad "PG-09r" "the job a reaped process.run child left was killed (rc=$RC9)" "$OUT"; fi

cat > "$W/mcp.naab" <<'EOF'
main {
  let r = <<sh
touch out/pg10sync
( sleep 2; touch out/pg10 ) > /dev/null 2>&1 &
echo started
>>
  print("R=" + r)
}
EOF
OUT=$(timeout 90 python3 "$PROBE" mcp "$NAAB" "$D" "$W/mcp.naab" 2>&1)
sleep 3.5
if ! has "VERDICT=pass" || ! mark pg10sync; then
    unm "PG-10" "the MCP worker did not run the program here (no pass verdict or no synchronous write)"
    printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
else
    ok "PG-10c" "CONTROL: the MCP worker ran the block and its synchronous write landed"
    if ! mark pg10; then ok "PG-10" "through naab-lang mcp the background job goes with the worker's group (decision 29)"
    else bad "PG-10" "a worker's background job outlived the call: the program's child left the worker's group" "$OUT"; fi
fi

echo "=== a terminal (Review 5) and the groups themselves ==="
cat > "$D/tty.naab" <<'EOF'
use process
main {
  let t = process.run("/bin/sh", ["-c", "[ -t 0 ] && echo IS-TTY || echo NOT-TTY"])
  print(t["stdout"])
  let r = process.run("/bin/sh", ["-c", "read x; echo got=$x > out/pg11"])
  print("READ-RC=" + string(r["exit_code"]))
}
EOF
if command -v script >/dev/null 2>&1; then
    OUT=$( (sleep 1.5; printf 'hello\n'; sleep 1) | timeout 30 script -qec "cd '$D' && '$NAAB' --timeout 8 tty.naab" /dev/null 2>&1 | tr -d '\r')
    if ! has "IS-TTY"; then unm "PG-11" "the probe's stdin was not the pty (no IS-TTY): the arm cannot see a terminal read"
    else
        ok "PG-11c" "CONTROL: under script, the child's stdin is the terminal"
        if [ "$(cat "$D/out/pg11" 2>/dev/null)" = "got=hello" ]; then
            ok "PG-11" "in the terminal's foreground a child that reads the terminal gets its input (not stopped by SIGTTIN)"
        else bad "PG-11" "a child reading the terminal did not get its input (stopped in a background group?)" "$OUT"; fi
    fi
else unm "PG-11" "script(1) is not installed: no pty to measure under"; fi

cat > "$D/grp.naab" <<'EOF'
use process
main {
  let a = <<sh
[ "$(cut -d' ' -f5 /proc/$$/stat)" = "$$" ] && echo SH-OWN || echo SH-SHARED
>>
  print(a)
  let b = process.run("/bin/sh", ["-c", "[ \"$(cut -d' ' -f5 /proc/$$/stat)\" = \"$$\" ] && echo RUN-OWN || echo RUN-SHARED"])
  print(b["stdout"])
}
EOF
OUT=$(cd "$D" && setsid timeout 60 "$NAAB" grp.naab 2>&1 < /dev/null); RC=$?
if [ "$RC" -eq 0 ] && has "SH-OWN" && has "RUN-OWN"; then ok "PG-12" "outside a terminal, a block's shell and a process.run child each lead a group of their own"
elif [ "$RC" -ne 0 ] || { ! has "SH-" && ! has "RUN-"; }; then unm "PG-12" "the probe did not run (rc=$RC)"; printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
else bad "PG-12" "a child shares naab-lang's group" "$OUT"; fi

# PG-13: exec() keeps the signal mask, and Spawn blocks SIGINT/SIGTERM/SIGHUP
# on the forking thread across fork(); inChild() must restore it, or every
# child would ignore a terminal's Ctrl-C and a SIGTERM. Read what exec handed
# over (HUP=0x1, INT=0x2, TERM=0x4000): grep exec'd directly by process.run
# reads its own mask; the persistent bash is read from OUTSIDE while it runs a
# builtin loop -- inside $(...) bash blocks SIGINT itself while it waits
# (observed, master too), which says nothing about what it inherited.
# Passes on master too, which blocked nothing.
cat > "$D/mask.naab" <<'EOF'
use process
main {
  let b = process.run("/usr/bin/grep", ["SigBlk", "/proc/self/status"])
  print("RUN-" + b["stdout"])
  let a = <<sh
echo $$ > out/mask.shpid
i=0; while [ $i -lt 3000000 ]; do i=$((i+1)); done
echo loop-done
>>
  print(a)
}
EOF
rm -f "$D/out/mask.shpid"
(cd "$D" && setsid timeout 60 "$NAAB" mask.naab > "$W/mask.out" 2>&1 < /dev/null) &
MPID=$!
for _ in $(seq 1 100); do [ -s "$D/out/mask.shpid" ] && break; sleep 0.1; done
SHB=""; SHP=$(cat "$D/out/mask.shpid" 2>/dev/null)
[ -n "$SHP" ] && SHB=$(awk '/^SigBlk/{print $2}' "/proc/$SHP/status" 2>/dev/null)
wait "$MPID"; RC=$?
OUT=$(cat "$W/mask.out")
RUNB=$(sed -n 's/^RUN-SigBlk:[[:space:]]*\([0-9a-fA-F]*\).*/\1/p' <<<"$OUT" | head -1)
if [ "$RC" -ne 0 ] || [ -z "$SHB" ] || [ -z "$RUNB" ] || ! has "loop-done"; then
    unm "PG-13" "the probe did not report both masks (rc=$RC sh=${SHB:-none} run=${RUNB:-none})"; printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
elif [ $(( 0x$SHB & 0x4003 )) -eq 0 ] && [ $(( 0x$RUNB & 0x4003 )) -eq 0 ]; then
    ok "PG-13" "a block's shell and a process.run child start with SIGINT/SIGTERM/SIGHUP unblocked"
else bad "PG-13" "a child started with a handled signal blocked (sh=$SHB run=$RUNB)" "$OUT"; fi

echo "=== children start with SIGPIPE and SIGXFSZ at their defaults (A277) ==="
# PG-14 and PG-15 measure what naab-lang does with a disposition it STARTED
# with at its default, so they set that start themselves: GitHub's runners
# start the suite with SIGPIPE ignored (build-linux at 377ae976: both arms read
# 0x1000 while SIGXFSZ was reset, and PG-14c, the ignored start, passed), and
# bash cannot reset a signal that was ignored when it started (POSIX).
# python3 dfl.py CMD...: run CMD with SIGPIPE and SIGXFSZ at their defaults.
cat > "$W/dfl.py" <<'EOF'
import os, signal, sys
signal.signal(signal.SIGPIPE, signal.SIG_DFL)
signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
os.execvp(sys.argv[1], sys.argv[1:])
EOF
sigline() { grep -o 'SigIgn:[^0-9a-fA-F]*[0-9a-fA-F]\{16\}' <<<"$1" | grep -o '[0-9a-fA-F]\{16\}$'; }
WRAPPED=$(sigline "$(bash -c "trap '' PIPE; exec python3 \"$W/dfl.py\" /usr/bin/grep SigIgn /proc/self/status" 2>&1)")
BARE=$(sigline "$(bash -c "trap '' PIPE; exec /usr/bin/grep SigIgn /proc/self/status" 2>&1)")
DFL_OK=0
if [ -z "$WRAPPED" ] || [ -z "$BARE" ]; then
    unm "PG-14w" "the wrapper probe read no SigIgn (wrapped=${WRAPPED:-none} bare=${BARE:-none})"
elif [ $(( 0x$BARE & 0x1000 )) -ne 0 ] && [ $(( 0x$WRAPPED & 0x1001000 )) -eq 0 ]; then
    ok "PG-14w" "CONTROL: started with SIGPIPE ignored, the wrapper hands its command both signals at their defaults (without it: $BARE)"
    DFL_OK=1
else bad "PG-14w" "CONTROL: the wrapper did not reset an inherited ignore (wrapped=$WRAPPED bare=$BARE)" ""; fi
# CPython's Py_Initialize() sets SIGPIPE (0x1000 in SigIgn) and SIGXFSZ
# (0x1000000) to SIG_IGN in naab-lang at startup, and an ignored signal
# survives exec. Each child reads its own SigIgn; a signal ignored when
# naab-lang STARTED stays ignored (PG-14c).
# sigof TAG TEXT: TAG's SigIgn, matched anywhere on a line -- on master the
# shell's "Broken pipe" stderr notice lands just before "SH-SigIgn:" on the
# same line, and a line-anchored match read that arm UNMEASURABLE.
# The MCP probe prints the output JSON-escaped ("\t" for the tab).
sigof() { grep -o "$1-SigIgn:[^0-9a-fA-F]*[0-9a-fA-F]\{16\}" <<<"$2" | head -1 | grep -o '[0-9a-fA-F]\{16\}$'; }
cat > "$D/sigign.naab" <<'EOF'
use process
main {
  let b = process.run("/usr/bin/grep", ["SigIgn", "/proc/self/status"])
  print("RUN-" + b["stdout"])
  let a = <<sh
grep SigIgn /proc/self/status | sed 's/^/SH-/'
yes | head -1 > /dev/null
echo yes-done
>>
  print(a)
}
EOF
OUT=$(cd "$D" && timeout 60 python3 "$W/dfl.py" "$NAAB" sigign.naab 2>&1); RC=$?
RUNI=$(sigof RUN "$OUT"); SHI=$(sigof SH "$OUT")
if [ "$DFL_OK" -ne 1 ]; then
    unm "PG-14" "no start wrapper that gives naab-lang SIGPIPE at its default (PG-14w)"
elif [ "$RC" -ne 0 ] || [ -z "$RUNI" ] || [ -z "$SHI" ] || ! has "yes-done"; then
    unm "PG-14" "the probe did not report both children's SigIgn (rc=$RC run=${RUNI:-none} sh=${SHI:-none})"; printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
elif [ $(( 0x$RUNI & 0x1001000 )) -eq 0 ] && [ $(( 0x$SHI & 0x1001000 )) -eq 0 ] && ! has "Broken pipe"; then
    ok "PG-14" "a process.run child and a block's shell start with SIGPIPE and SIGXFSZ at their defaults; yes | head -1 ends quietly"
else bad "PG-14" "a child inherited an ignored SIGPIPE or SIGXFSZ (run=$RUNI sh=$SHI)" "$OUT"; fi

OUT=$(cd "$D" && timeout 60 bash -c "trap '' PIPE; exec \"$NAAB\" sigign.naab" 2>&1); RC=$?
RUNI=$(sigof RUN "$OUT")
if [ "$RC" -ne 0 ] || [ -z "$RUNI" ]; then
    unm "PG-14c" "the probe did not report the child's SigIgn (rc=$RC)"
elif [ $(( 0x$RUNI & 0x1000 )) -ne 0 ] && [ $(( 0x$RUNI & 0x1000000 )) -eq 0 ]; then
    ok "PG-14c" "started with SIGPIPE ignored, the child keeps it ignored and gets SIGXFSZ's default"
else bad "PG-14c" "the startup disposition was not kept (run=$RUNI: want 0x1000 set, 0x1000000 clear)" "$OUT"; fi

H="$W/hook"; mkdir -p "$H/out"
cat > "$H/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "hooks": {"on_complete": {"command": "/bin/sh",
   "args": ["-c", "grep SigIgn /proc/self/status | sed 's/^/HOOK-/' > $H/out/hook_sigign"], "timeout": 5}}}
EOF
printf 'main {\n  print("hooked")\n}\n' > "$H/h.naab"
HOUT=$(cd "$H" && timeout 60 python3 "$W/dfl.py" "$NAAB" h.naab 2>&1); HRC=$?
OUT=$(cat "$H/out/hook_sigign" 2>/dev/null); HI=$(sigof HOOK "$OUT")
if [ "$DFL_OK" -ne 1 ]; then
    unm "PG-15" "no start wrapper that gives naab-lang SIGPIPE at its default (PG-14w)"
elif [ "$HRC" -ne 0 ] || [ -z "$HI" ]; then
    unm "PG-15" "the on_complete hook did not report its SigIgn (rc=$HRC)"; printf '%s\n' "$HOUT" | head -5 | sed 's/^/       -> /'
elif [ $(( 0x$HI & 0x1001000 )) -eq 0 ]; then ok "PG-15" "an operator hook starts with SIGPIPE and SIGXFSZ at their defaults"
else bad "PG-15" "the hook inherited an ignored SIGPIPE or SIGXFSZ (SigIgn=$HI)" "$HOUT"; fi

cat > "$W/mcpsig.naab" <<'EOF'
use process
main {
  let b = process.run("/usr/bin/grep", ["SigIgn", "/proc/self/status"])
  print("MCP-" + b["stdout"])
}
EOF
OUT=$(timeout 90 python3 "$PROBE" mcp "$NAAB" "$D" "$W/mcpsig.naab" 2>&1)
MI=$(sigof MCP "$OUT")
if ! has "VERDICT=pass" || [ -z "$MI" ]; then
    unm "PG-16" "the MCP worker did not report its child's SigIgn"; printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
elif [ $(( 0x$MI & 0x1001000 )) -eq 0 ]; then ok "PG-16" "through naab-lang mcp, a worker's child starts with SIGPIPE and SIGXFSZ at their defaults"
else bad "PG-16" "a worker's child inherited an ignored SIGPIPE or SIGXFSZ (SigIgn=$MI)" "$OUT"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
