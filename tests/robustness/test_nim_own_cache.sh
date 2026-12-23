#!/usr/bin/env bash
# ============================================================
# test_nim_own_cache.sh -- two Nim blocks compiled at the same moment each
# get their own result (A356)
#
# THE FAILURE THIS CATCHES
#
# The Nim executor writes every block to a file named src.nim and named no
# cache directory, so every Nim block of a user -- in one program or in
# several -- was compiled in ~/.cache/nim/src_d. Two compiles at once
# overwrote each other's C files there, and a block could return the value of
# another block: on 678b7497 one program with two async fns gave a wrong value
# in 6 of 6 runs. So a block's checks could read one text while another text's
# program ran. The compiler is now given a cache directory inside the block's
# own temporary directory, which is removed with it.
#
#   NC-01  a compiler stand-in records its arguments: four blocks (two through
#          executeWithReturn(), two through a runtime's .exec(), which is
#          execute()) each name a cache directory, no two the same, each beside
#          that block's own source file. CONTROL in the same arm: the stand-in
#          was called four times and its program's output is the block's value.
#   NC-02  nothing of those directories is left when the run ends
#   NC-03  real Nim, CONTROL: the two values one after the other are right
#   NC-04  real Nim: two async fns at once, each value its own, 4 rounds
#   NC-05  real Nim: two programs at once with one HOME, each value its own,
#          4 rounds
#   NC-06  real Nim: no ~/.cache/nim is made (the real compiler takes the
#          option; NC-01's stand-in cannot show that)
#
# Red first, on 678b7497: NC-01, NC-04, NC-05 and NC-06 fail, NC-02 is
# UNMEASURABLE. NC-04's program was wrong in 6 of 6 unfixed runs. NC-05 had a
# wrong value or a failed compile in 4 of 4 rounds; in an earlier measurement
# 4 of 12 program runs were wrong, so an unfixed build could pass that arm by
# luck. NC-01 and NC-06 do not depend on timing.
#
# Kill table (each mutant rebuilt, suite re-run; observed 2026-12-23):
#   execute() without --nimcache             -> NC-01
#   executeWithReturn() without --nimcache   -> NC-01, NC-04, NC-05, NC-06
#   one cache directory shared by all blocks -> NC-01, NC-02, NC-04, NC-05
#   a directory per block, beside its own    -> NC-01, NC-02
#
# The .exec() calls take a string: `r.exec(<<nim ...>>)` runs the block as an
# argument first, so it never reaches execute() with the block's text (A357).
#
# NC-03..NC-06 need nim on PATH and are SKIP / UNMEASURABLE without it (CI
# installs no Nim); NC-01 and NC-02 need no compiler.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
ROUNDS="${NC_ROUNDS:-4}"
source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-nimcache-XXXXXX")" || exit 1
trap 'rm -rf "${W:?}"' EXIT

PASS=0; FAIL=0; SKIP=0
ok()   { echo "  PASS [$1] $2"; PASS=$((PASS+1)); }
bad()  { echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && sed 's/^/       | /' <<<"$3"; FAIL=$((FAIL+1)); }
skip() { echo "  SKIP [$1] $2"; SKIP=$((SKIP+1)); }
report() { echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"; }

echo "=== Each Nim block compiles in its own cache directory (A356) ==="

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        skip "NC-01" "the stand-in compiler is a shell script -- UNMEASURABLE on Windows"
        report; exit 0 ;;
esac

# run DIR FILE [PATH_PREFIX] -> OUT, RC. HOME is the arm's own.
run() {
    RC=0
    OUT="$(cd "$1" && HOME="$1/home" TMPDIR="$1/tmp" PATH="${3:+$3:}$PATH" \
           env -u XDG_CACHE_HOME timeout 120 "$NAAB" run --no-governance "$2" 2>&1)" || RC=$?
}
arm() { mkdir -p "$W/$1/home" "$W/$1/tmp"; echo "$W/$1"; }

# ---- NC-01, NC-02: the arguments, through both compile sites ----------------
D="$(arm stub)"; mkdir -p "$D/bin"
cat > "$D/bin/nim" <<EOF
#!/bin/sh
out= cache= src=
for a in "\$@"; do
    case "\$a" in
        -o:*)         out=\${a#-o:} ;;
        --nimcache:*) cache=\${a#--nimcache:} ;;
        *.nim)        src=\$a ;;
    esac
done
[ -n "\$out" ] || exit 0          # a version probe, not a compile
printf '%s|%s\n' "\$cache" "\$(dirname "\$src")" >> "$D/calls"
[ -n "\$cache" ] && mkdir -p "\$cache" && : > "\$cache/made-here"
printf '#!/bin/sh\necho stand-in-ran\n' > "\$out"
chmod +x "\$out"
EOF
chmod +x "$D/bin/nim"
cat > "$D/p.naab" <<'EOF'
main {
    let a = <<nim
1 + 1
>>
    let b = <<nim
2 + 2
>>
    runtime r = nim.start()
    r.exec("for i in 0..0: discard")
    r.exec("for i in 0..1: discard")
    print("A=" + string(a) + " B=" + string(b))
}
EOF
run "$D" p.naab "$D/bin"
CALLS="$(cat "$D/calls" 2>/dev/null)"
n_calls="$(grep -c . <<<"$CALLS")"
n_named="$(cut -d'|' -f1 <<<"$CALLS" | grep -c .)"
n_distinct="$(cut -d'|' -f1 <<<"$CALLS" | grep . | sort -u | wc -l | tr -d ' ')"
n_own="$(awk -F'|' '$1 != "" && index($1, $2 "/") == 1' <<<"$CALLS" | grep -c .)"
if [ "$n_calls" -ne 4 ] || ! grep -q "A=stand-in-ran B=stand-in-ran" <<<"$OUT"; then
    bad "NC-01" "CONTROL: expected 4 compiles by the stand-in and its value; got $n_calls (exit $RC)" "$(tail -5 <<<"$OUT")"
elif [ "$n_named" -eq 4 ] && [ "$n_distinct" -eq 4 ] && [ "$n_own" -eq 4 ]; then
    ok "NC-01" "4 compiles over both compile sites, 4 cache directories, each beside its own source"
else
    bad "NC-01" "of 4 compiles $n_named named a cache directory, $n_distinct distinct, $n_own beside the block's source" "$CALLS"
fi
if [ "$n_named" -eq 0 ] || [ "$n_calls" -ne 4 ]; then
    skip "NC-02" "no cache directory was named -- UNMEASURABLE"
else
    left="$(while IFS='|' read -r c _; do [ -n "$c" ] && [ -e "$c" ] && echo "$c"; done <<<"$CALLS")"
    if [ -z "$left" ]; then ok "NC-02" "the cache directories went with their blocks"
    else bad "NC-02" "cache directories left behind" "$left"; fi
fi

# ---- NC-03..NC-06: the real compiler ----------------------------------------
if ! command -v nim >/dev/null 2>&1; then
    for a in NC-03 NC-04 NC-05 NC-06; do skip "$a" "nim is not on PATH -- UNMEASURABLE"; done
    report; [ "$FAIL" -eq 0 ]; exit
fi

D="$(arm real)"
printf 'main {\n    let a = <<nim\n"seq-A"\n>>\n    let b = <<nim\n"seq-B"\n>>\n    print("A=" + string(a) + " B=" + string(b))\n}\n' > "$D/seq.naab"
run "$D" seq.naab
if ! grep -qx "A=seq-A B=seq-B" <<<"$OUT"; then
    bad "NC-03" "CONTROL: two blocks one after the other (exit $RC) -- the arms below measure nothing" "$(tail -5 <<<"$OUT")"
    for a in NC-04 NC-05 NC-06; do skip "$a" "Nim blocks do not run here -- UNMEASURABLE"; done
    report; exit 1
fi
ok "NC-03" "CONTROL: two blocks one after the other each give their own value"

wrong=""
for i in $(seq 1 "$ROUNDS"); do
    cat > "$D/async.naab" <<EOF
async fn a() {
    let v = <<nim
"async-A-$i"
>>
    return v
}
async fn b() {
    let v = <<nim
"async-B-$i"
>>
    return v
}
main {
    let x = a()
    let y = b()
    let xa = await x
    let yb = await y
    print("A=" + string(xa) + " B=" + string(yb))
}
EOF
    run "$D" async.naab
    grep -qx "A=async-A-$i B=async-B-$i" <<<"$OUT" || wrong="$wrong
round $i (exit $RC): $(tail -1 <<<"$OUT" | cut -c1-200)"
done
if [ -z "$wrong" ]; then ok "NC-04" "two async fns at once, $ROUNDS rounds: each value its own"
else bad "NC-04" "two Nim blocks at once in one program" "${wrong#?}"; fi

for k in 1 2; do
    mkdir -p "$D/p$k"
    printf 'main {\n    let v = <<nim\n"program-%s"\n>>\n    print("V=" + string(v))\n}\n' "$k" > "$D/p$k/p.naab"
done
wrong=""
for i in $(seq 1 "$ROUNDS"); do
    pids=""
    for k in 1 2; do
        ( cd "$D/p$k" && HOME="$D/home" TMPDIR="$D/tmp" env -u XDG_CACHE_HOME \
            timeout 120 "$NAAB" run --no-governance p.naab > out 2>&1 ) &
        pids="$pids $!"
    done
    wait $pids
    for k in 1 2; do
        grep -qx "V=program-$k" "$D/p$k/out" || wrong="$wrong
round $i, program $k: $(tail -1 "$D/p$k/out" | cut -c1-200)"
    done
done
if [ -z "$wrong" ]; then ok "NC-05" "two programs at once, $ROUNDS rounds: each value its own"
else bad "NC-05" "two programs with a Nim block each, one HOME" "${wrong#?}"; fi

if [ ! -e "$D/home/.cache/nim" ]; then ok "NC-06" "no shared ~/.cache/nim was made"
else bad "NC-06" "Nim blocks still use the shared cache" "$(find "$D/home/.cache/nim" -maxdepth 1 | head -5)"; fi

report
[ "$FAIL" -eq 0 ]
