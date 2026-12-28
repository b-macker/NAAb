#!/usr/bin/env bash
# ============================================================
# test_config_swap_helper.sh -- one swap operator per directory
#
# tests/helpers/config_swap.sh replaces govern.json under a running program for
# 40 suites. Two operators on one directory answer the same request: a program
# is told the swap is done while the other is still writing, and reads an old,
# half-written or empty file. That is how test_bounded_healing.sh BH-05 failed
# on GitHub (2026-12-28): it deletes its directory before each arm, and the
# note naming the operator to stop was in there.
#
#   SW-01  a directory deleted and made again has one operator, not two
#   SW-02  and every swap it answers left the files that were asked for
#   SW-03  CONTROL: with leftover operators planted, the same probe sees swaps
#          answered over the wrong files
#
# KILL TABLE (observed 2026-12-28): the helper as it was -> SW-01 SW-02.
# Runs no NAAb program (dead_interpreter_allowlist.txt: tool).
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    echo "  UNMEASURABLE [SW-*] processes are counted with ps here; Linux and macOS run this"; exit 0 ;;
esac
HELPER="${SWAP_HELPER:-$SCRIPT_DIR/../helpers/config_swap.sh}"
source "$HELPER"
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; }
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_swaphelper.XXXXXX"); [ -d "$W" ] || exit 1
export TMPDIR="$W"
trap 'stop_swap_operators; rm -rf "${W:?}"' EXIT
D="$W/run"; mkdir -p "$W/src"
for x in a b; do printf "%0900d" 0 | tr 0 "$x" > "$W/src/$x.json"; echo "sig-$x" > "$W/src/$x.sig"; done
# A killed one can stay listed as a zombie (a container whose pid 1 does not
# reap), and kill -0 succeeds on it.
alive() {
    local p n=0
    while IFS=$'\t' read -r p _; do
        kill -0 "$p" 2>/dev/null || continue
        case "$(ps -o stat= -p "$p" 2>/dev/null)" in Z*) ;; *) n=$((n+1)) ;; esac
    done < "$(_swap_registry)"
    echo "$n"
}
# N swaps in $D; prints how many were answered over files other than the ones asked for.
swaps() {
    (cd "$D" && python3 - "$1" <<'P'
import os, sys, time
wrong = 0
def have(path):
    try:
        with open(path, "rb") as f: return f.read()
    except OSError:
        return None
for i in range(int(sys.argv[1])):
    x = "ab"[i % 2]
    try: os.remove(".swapq/.swap_done")
    except OSError: pass
    with open(".swapq/.swap_req", "w", encoding="ascii", newline="\n") as f:
        f.write("../src/%s.sig\tgovern.json.sig\n../src/%s.json\tgovern.json\n" % (x, x))
    open(".swapq/.swap_req.ready", "w").close()
    end = time.time() + 20
    while not os.path.exists(".swapq/.swap_done") and time.time() < end: time.sleep(0.05)
    if (have("govern.json.sig"), have("govern.json")) != (have("../src/%s.sig" % x), have("../src/%s.json" % x)):
        wrong += 1
print(wrong)
P
    )
}
fresh() { rm -rf "${D:?}"; mkdir -p "$D"; ( cd "$D" && start_swap_operator "$D" ); }

echo "=== one swap operator per directory ==="
fresh; fresh; fresh
n=$(alive)
if [ "$n" = 1 ]; then ok SW-01 "a directory deleted and made again has one operator"
else bad SW-01 "$n operators serve one directory"; fi
w=$(swaps 60)
if [ "$w" = 0 ]; then ok SW-02 "60 swaps, each left the files that were asked for"
else bad SW-02 "$w of 60 swaps were answered over other files"; fi
# More operators, as leftover ones were: started under another registry. How
# often they collide depends on their timing (5 to 49 of 120, observed), so the
# probe goes on until it has seen one, 600 swaps at most.
for i in 1 2 3; do
    mkdir "$W/other$i"
    ( export TMPDIR="$W/other$i"; cd "$D" && start_swap_operator "$D"; cat "$(_swap_registry)" >> "$W/planted" )
done
seen=0; asked=0
while [ "$seen" -eq 0 ] && [ "$asked" -lt 600 ]; do seen=$(swaps 60); asked=$((asked + 60)); done
while IFS=$'\t' read -r p _; do _swap_kill "$p"; done < "$W/planted"
if [ "$seen" -gt 0 ]; then ok SW-03 "CONTROL: with leftover operators, $seen of 60 swaps were answered over other files"
else bad SW-03 "CONTROL: leftover operators changed nothing in $asked swaps, so SW-02 proves nothing"; fi
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
