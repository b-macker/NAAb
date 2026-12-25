#!/usr/bin/env bash
# ============================================================
# test_python_block_turns.sh -- one embedded Python block at a time (A273)
#
# THE DEFECT
#
# Every embedded Python block runs in __main__'s one dictionary, which
# docs/GOVERNANCE-LIMITS.md 2.3 documents: a variable one block sets is
# visible to later blocks. Two blocks that overlapped -- async fns, while one
# slept or waited on I/O with the GIL released -- overwrote each other's bound
# variables and the executor's own stdout-capture names. Observed on master
# b04b6fe9: four async fns each running `<<python[n] time.sleep(1); n >>`
# summed to 8, 16 or 4 instead of 10, each run printing 6 NameError tracebacks
# for `_naab_stdout`/`_naab_old_stdout`.
#
# THE FIX (decision 32): naab::pyconf::runEmbeddedPython() gives one block the
# turn at a time, process-wide; the capture objects are held in C. A thread
# waiting for the turn still answers to its time limit.
#
# ARMS
#   SB-01   four concurrent async fns' bound blocks sum to 10, no traceback
#   SB-01s  PINNED (decision 32): the blocks ran one at a time (the run took
#           >= 3.5 s for four 1 s sleeps), the decided cost; fails on master,
#           where they overlap
#   SB-02   a block whose per_block limit fires while it waits for another
#           block's turn gives up: it never runs (its marker is absent) and
#           the run is refused (exit 3)
#   SB-02c  CONTROL: the same program with a 10 s limit runs both blocks
# Red first: on master b04b6fe9 SB-01, SB-01s and SB-02 fail (SB-02: the
# second block ran beside the first); SB-02c passes there.
# ============================================================
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB_OVERRIDE:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/python_embedded.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "  FAIL [SB-pre] naab-lang not built at $NAAB"; exit 1; }
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_pyturns_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT
# cfg DIR EXTRA: a project allowing embedded Python only
cfg() {
    mkdir -p "$1/out"
    cat > "$1/govern.json" <<EOF
{"version": "3.0", "mode": "enforce",
 "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": false}, "filesystem": {"mode": "write"}},
 "languages": {"allowed": ["python"]}$2}
EOF
}
has() { grep -qF -- "$1" <<<"$OUT"; }
now_ms() { python3 -c 'import time; print(int(time.monotonic() * 1000))'; }

D="$W/sum"; cfg "$D" ""
cat > "$D/p.naab" <<'EOF'
async fn work(n) {
  let v = <<python[n]
import time
time.sleep(1)
n
>>
  return v
}
main {
  let a = work(1)
  let b = work(2)
  let c = work(3)
  let d = work(4)
  let s = (await a) + (await b) + (await c) + (await d)
  print("SUM=" + string(s))
}
EOF
T0=$(now_ms); OUT=$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1); RC=$?; T1=$(now_ms)
MS=$((T1 - T0))
if ! has "SUM=" || ! python_embedded "$NAAB"; then
    unm "SB-01" "Python did not run the probe inside NAAb here (rc=$RC)"; printf '%s\n' "$OUT" | head -5 | sed 's/^/       -> /'
else
    if has "SUM=10" && ! has "NameError"; then ok "SB-01" "four concurrent async fns' bound blocks sum to 10, no traceback"
    else bad "SB-01" "concurrent blocks read each other's bound values ($(grep -o 'SUM=[0-9]*' <<<"$OUT"), $(grep -c NameError <<<"$OUT") NameError lines)" "$OUT"; fi
    if [ "$MS" -ge 3500 ]; then ok "SB-01s" "PINNED (decision 32): the four 1 s blocks ran one at a time (${MS} ms)"
    else bad "SB-01s" "the blocks overlapped (${MS} ms for four 1 s sleeps)" "$OUT"; fi
fi

# SB-02: the holder takes the turn first and holds it 1.5 s; the waiter's
# 1 s limit fires while it waits. main awaits the waiter first.
two_blocks() {
    cat > "$1/p.naab" <<'EOF'
use time
async fn holder() {
  let v = <<python
import time
time.sleep(1.5)
"held"
>>
  return v
}
async fn waiter() {
  let v = <<python
open("out/waiter_ran", "w").write("x")
"waited"
>>
  return v
}
main {
  let h = holder()
  time.sleep(0.3)
  let w = waiter()
  print("W=" + (await w))
  print("H=" + (await h))
}
EOF
}
D="$W/wait"; cfg "$D" ',"limits":{"timeout":{"per_block":1}}'; two_blocks "$D"
OUT=$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1); RC=$?
D2="$W/waitc"; cfg "$D2" ',"limits":{"timeout":{"per_block":10}}'; two_blocks "$D2"
OUT2=$(cd "$D2" && timeout 60 "$NAAB" p.naab 2>&1); RC2=$?
if [ "$RC2" -eq 0 ] && grep -qF "W=waited" <<<"$OUT2" && grep -qF "H=held" <<<"$OUT2" && [ -e "$D2/out/waiter_ran" ]; then
    ok "SB-02c" "CONTROL: with a 10 s limit both blocks run"
    if [ "$RC" -eq 3 ] && [ ! -e "$D/out/waiter_ran" ]; then ok "SB-02" "a block whose limit fires while it waits for the turn never runs, and the run is refused (exit 3)"
    else bad "SB-02" "the waiting block ran, or the run was not refused (rc=$RC, marker=$([ -e "$D/out/waiter_ran" ] && echo yes || echo no))" "$OUT"; fi
else
    unm "SB-02" "the control program did not run both blocks here (rc=$RC2)"; printf '%s\n' "$OUT2" | head -5 | sed 's/^/       -> /'
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
