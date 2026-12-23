#!/bin/bash
# A350: a C# block must not kill the user's other processes.
#
# `standard`, the level an enforced config gets by default, starts a block with
# RLIMIT_NPROC 0. Mono starts a thread before the program's first line, so there
# it can only crash; its crash handler forks a helper, does not check the result,
# and ends with kill(helper, SIGKILL) -- kill(-1, SIGKILL) when the fork failed,
# which is every process the user owns. Observed on master 3e6b4dfa as an ordinary
# user with Mono 6.8. Root is not bound by the limit, which is why no suite saw it.
#
# Two layers, each with its own arms:
#   - naab-lang refuses C# where the limit binds, before it starts anything;
#   - every child is started with MONO_DEBUG holding no-gdb-backtrace, the handler's
#     own switch, so a Mono that crashes for another reason does not fork either.
#
# The stand-in arms need no Mono. MK-04 runs the real one, and only as a user id no
# one else has, from root: it never runs as the user who started this suite.
#
#   MK-00  CONTROL: at elevated a stand-in mono runs and its output is the value
#   MK-01  it was started with no-gdb-backtrace
#   MK-01u ... beside the options the user already had in MONO_DEBUG
#   MK-02  at standard an ordinary user's block is refused, and mono never started
#   MK-02c CONTROL: the same user, the same program, at elevated runs
#   MK-03  CONTROL: root, whom the limit does not bind, still runs C# at standard
#   MK-04  real Mono: another process of the user is alive after the block
#   MK-04c CONTROL: that process is one the user could have killed
#
# Kill table (observed 2026-12-23, as root with Mono 6.8, one mutant at a time;
# none on: all 8 pass):
#   M1 mono not given no-gdb-backtrace              MK-01, MK-01u
#   M2 the user's own MONO_DEBUG options dropped    MK-01u
#   M3 C# not refused where the limit binds         MK-02 (MK-04 holds: the switch
#                                                   alone keeps the process alive)
#   M4 ... refused for root as well                 MK-03
#   M5 both layers out                              MK-01, MK-01u, MK-02, MK-04
# Red first (observed, master 3e6b4dfa): the same four as M5.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="$(cd "$SCRIPT_DIR/../.." && pwd)/build/naab-lang"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL+1)); }
skip() { echo "  SKIP: $1"; SKIP=$((SKIP+1)); }
echo "=== A C# block kills nobody (A350) ==="
[ -x "$NAAB" ] || { echo "  FAIL: naab-lang not built"; exit 1; }
if [ -n "${WINDIR:-}" ]; then
    echo "  SKIP: UNMEASURABLE on Windows: no process limit, no stand-in shell scripts"
    exit 0
fi

# In /tmp, not TMPDIR: the other user must reach it, and a test runner's own
# temporary directory is closed to them.
W="$(mktemp -d /tmp/naab_csk_XXXXXX)"
trap 'rm -rf "$W"' EXIT
chmod 755 "$W"
mkdir "$W/bin"
cat > "$W/bin/mcs" <<'S'
#!/bin/sh
for a in "$@"; do case "$a" in -out:*) : > "${a#-out:}" ;; esac; done
S
cat > "$W/bin/mono" <<'S'
#!/bin/sh
echo "ran:MONO_DEBUG=$MONO_DEBUG"
S
chmod 755 "$W/bin/mcs" "$W/bin/mono"
cp "$NAAB" "$W/naab-lang"; chmod 755 "$W/naab-lang"

arm() {     # NAME LEVEL -> a directory anyone may write, holding the program
    local d="$W/$1"
    mkdir "$d"
    printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "%s"}}\n' "$2" > "$d/govern.json"
    printf 'main {\n    let r = <<csharp\n40 + 2\n    >>\n    print("VALUE", r)\n}\n' > "$d/p.naab"
    chmod 777 "$d"
    echo "$d"
}
block() {   # DIR [PREFIX...] -> output
    local d="$1"; shift
    (cd "$d" && "$@" env HOME="$d" TMPDIR="$d" PATH="$W/bin:$PATH" timeout 60 "$W/naab-lang" p.naab 2>&1)
}

D=$(arm elevated elevated)
OUT=$(MONO_DEBUG= block "$D")
if grep -q '^VALUE ran:' <<<"$OUT"; then
    pass "MK-00: control: a stand-in mono runs at elevated"
    grep -q '^VALUE ran:.*no-gdb-backtrace' <<<"$OUT" && pass "MK-01: mono starts with no-gdb-backtrace" \
        || fail "MK-01: mono started without no-gdb-backtrace: $(grep '^VALUE' <<<"$OUT")"
    OUT=$(MONO_DEBUG=explicit-null-checks block "$D")
    grep -q '^VALUE ran:MONO_DEBUG=explicit-null-checks,no-gdb-backtrace$' <<<"$OUT" \
        && pass "MK-01u: the user's own MONO_DEBUG options are kept" \
        || fail "MK-01u: MONO_DEBUG became: $(grep '^VALUE' <<<"$OUT")"
else
    fail "MK-00: the stand-in mono did not run, nothing below means anything: $(grep -im1 error <<<"$OUT")"
fi

AS=()
if [ "$(id -u)" -eq 0 ]; then
    command -v setpriv >/dev/null && AS=(setpriv --reuid=61347 --regid=61347 --clear-groups)
    # through env: setpriv itself still holds root's right to open any path
    if [ ${#AS[@]} -gt 0 ] && ! "${AS[@]}" env "$W/naab-lang" version >/dev/null 2>&1; then AS=(); fi
fi
if [ "$(id -u)" -eq 0 ] && [ ${#AS[@]} -eq 0 ]; then
    skip "MK-02..MK-04 UNMEASURABLE: root here, and no way to run as another user"
else
    D=$(arm standard standard)
    OUT=$(block "$D" ${AS[@]+"${AS[@]}"})
    if grep -q 'csharp execution denied by sandbox' <<<"$OUT" && ! grep -q 'ran:' <<<"$OUT"; then
        pass "MK-02: an ordinary user's C# block is refused at standard before mono starts"
    else
        fail "MK-02: not refused: $(grep -im1 'VALUE\|error' <<<"$OUT")"
    fi
    D=$(arm elevated_user elevated)
    OUT=$(block "$D" ${AS[@]+"${AS[@]}"})
    grep -q '^VALUE ran:' <<<"$OUT" && pass "MK-02c: control: the same user runs it at elevated" \
        || fail "MK-02c: $(grep -im1 error <<<"$OUT")"
fi

if [ "$(id -u)" -eq 0 ]; then
    D=$(arm standard_root standard)
    OUT=$(block "$D")
    grep -q '^VALUE ran:' <<<"$OUT" && pass "MK-03: control: root still runs C# at standard" \
        || fail "MK-03: $(grep -im1 error <<<"$OUT")"
else
    skip "MK-03 needs root"
fi

if [ "$(id -u)" -ne 0 ] || [ ${#AS[@]} -eq 0 ]; then
    skip "MK-04 UNMEASURABLE: only run from root, as a user id of its own"
elif ! command -v mono >/dev/null || ! command -v mcs >/dev/null; then
    skip "MK-04 UNMEASURABLE: Mono is not installed"
else
    D=$(arm real standard)
    "${AS[@]}" setsid sleep 97 2>/dev/null &
    sleep 0.3
    PID=$(pgrep -u 61347 -x sleep | head -1)
    (cd "$D" && "${AS[@]}" setsid -w env HOME="$D" TMPDIR="$D" timeout 60 "$W/naab-lang" p.naab >"$D/out.txt" 2>&1) 2>/dev/null
    sleep 0.5
    if [ -z "$PID" ]; then
        fail "MK-04: the other process never started"
    elif kill -0 "$PID" 2>/dev/null; then
        pass "MK-04: the user's other process is alive after a real C# block"
        "${AS[@]}" kill -KILL "$PID" 2>/dev/null; sleep 0.2
        kill -0 "$PID" 2>/dev/null && fail "MK-04c: that process could not be killed by its user" \
            || pass "MK-04c: control: its user could have killed it"
    else
        fail "MK-04: the C# block killed the user's other process"
    fi
    wait 2>/dev/null
fi

echo ""
echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
