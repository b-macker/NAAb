#!/usr/bin/env bash
# test_contra013_reach.sh -- CONTRA-013 fires only while a separate-process
# language can run (F-03; Bundle 17)
#
# CONTRA-013 tells the operator that capabilities.filesystem path rules do not
# reach a separate-process language. It was written (#226) before the
# shell-off gate (#298) and fired whenever a path rule was set below
# `restricted` -- under configs that refuse every separate-process language,
# and with its own remedy ("block the subprocess languages in
# languages.blocked") applied (observed on master 314bccfd). A warning that
# cannot be silenced by doing what it says is noise operators learn to ignore.
# It now asks the gates' own rules: shell disabled refuses every
# separate-process executor; otherwise a runtime runs when the language lists
# admit it. In-process: QuickJS, SQLite, and Python where NAAb can load it.
#
#   CT-00c  CONTROL a path rule and default languages: fires
#   CT-01   shell disabled: does not fire
#   CT-02   every separate-process language blocked: does not fire
#   CT-03   allowed only javascript and sql: does not fire
#   CT-04c  CONTROL allowed javascript and node (node is a subprocess runtime): fires
#   CT-05   allowed python: fires exactly when this build runs Python as a
#           subprocess (measured first: <<python>> under shell off)
#   CT-06c  CONTROL sandbox restricted: does not fire (unchanged)
#   CT-07   CONTRA-013's text names what the embedded Python check does not
#           see (A250(b)): it used to say the rules held in that executor.
#           Measured without Landlock (no_landlock.py), where the hook is the
#           only layer; CT-07L with Landlock ABI 3+, where the Python thread is
#           confined too (Bundle 24 PR 4): the text names that thread and what
#           Landlock cannot express, and no longer the dir_fd gap
#
# CONTRA-015 (Bundle 24 PR 2, A250(a)): filesystem.mode "read"/"none" and
# network.enabled false do not reach a separate-process language either, and
# CONTRA-013 fired only for path lists. Same reachability helper, so the same
# silence rules. No path lists in these configs, so CONTRA-013 stays silent.
#   CF-00c  CONTROL defaults (mode write, network on): does not fire
# Since Bundle 24 PR 3 Linux Landlock applies the mode to a separate-process
# child where the kernel has ABI 3+, and then CONTRA-015 no longer names it.
# The PR 2 claims are measured without Landlock (tools/oscage/no_landlock.py,
# a seccomp filter answering ENOSYS, so os_confinement "auto" confines
# nothing), and the Landlock side beside them:
#   CF-01   without Landlock: mode "read", shell on: fires, naming the mode
#   CF-01b  without Landlock: mode "none": fires
#   CF-01L  with Landlock: mode "read" does not fire (the mode is enforced)
#   CF-01bL with Landlock: mode "none" does not fire
#   CF-02   network.enabled false: fires, naming the network
#   CF-03   both narrowed, shell disabled: does not fire
#   CF-04   both narrowed, sandbox restricted: does not fire
#   CF-05   both narrowed, only javascript and sql allowed: does not fire
#   CF-06   PINNED, the warning's claim, without Landlock: under mode "read"
#           a <<sh>> block writes a file while file.write is refused
#   CF-06L  with Landlock the same <<sh>> write is refused (the block ran) --
#           why CONTRA-015 stops naming the mode there; CF-06 is its control
#   CF-07   CONTRA-015's text carries none of the phrases
#           test_init_governance.sh Test 10 reads as "a setting that does
#           nothing": it names a reach, not a dead setting
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-09 on a build that embeds Python):
#   reachability ignored (master's condition)    CT-01, CT-02, CT-03, CT-05
#   node treated as in-process                   CT-04c
#   python never in-process                      CT-05
#   python always in-process                     CT-05 where Python is a separate program
#                                                (not run: it was loaded here)
# Bundle 24 PR 2 (observed 2026-12-03, a build that embeds Python):
#   CONTRA-015 block removed                     CF-01 CF-01b CF-02 CF-07
#   CONTRA-015 ignores reachability              CF-03 CF-04 CF-05
#   CONTRA-015's network half dropped            CF-02
#   CONTRA-013's old text                        CT-07
# Bundle 24 PR 3 (observed 2026-12-04, root, Landlock ABI 7, one run):
#   CONTRA-015's file half ignores the ABI       CF-01L CF-01bL
#   (the no-Landlock arms are measured under tools/oscage/no_landlock.py;
#   the CONTRA-013 text under Landlock is test_os_confinement.sh OC-19)
# Red first (observed, master 314bccfd, a build that embeds Python): CT-01,
# CT-02, CT-03 and CT-05 fail; the controls pass.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/landlock.sh"   # CF arms run with and without Landlock
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_contra13_XXXXXX")
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -6 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

if [ ! -x "$NAAB" ] && [ ! -x "$NAAB.exe" ]; then echo "UNMEASURABLE: naab-lang not built"; exit 1; fi

# run ID SANDBOX SHELL LANGUAGES_JSON
run() {
    local d="$W/$1"; mkdir -p "$d"
    printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "%s"},
 "capabilities": {"shell": {"enabled": %s}, "filesystem": {"mode": "read", "blocked_paths": ["vault/"]}},
 "languages": %s}\n' "$2" "$3" "$4" > "$d/govern.json"
    printf 'main {\n    print("RAN=ok")\n}\n' > "$d/p.naab"
    RC=0; OUT=$(cd "$d" && timeout 60s ${R13_PREFIX:-} "$NAAB" p.naab 2>&1) || RC=$?
}
fires() { grep -q "CONTRA-013" <<<"$OUT"; }
ran()   { grep -q "RAN=ok" <<<"$OUT"; }

SUBPROC='["shell", "node", "typescript", "ruby", "go", "cpp", "csharp", "rust", "nim", "php", "julia", "zig", "python"]'
echo "=== CONTRA-013 fires only while a separate-process language can run ==="

run ct00 elevated true '{}'
if ran && fires; then pass CT-00c "CONTROL: a path rule with default languages fires"
else fail CT-00c "the control config did not fire CONTRA-013 (rc=$RC)" "$OUT"
     echo ""; echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"; exit 1; fi

run ct01 elevated false '{}'
if ran && ! fires; then pass CT-01 "shell disabled: does not fire"
else fail CT-01 "fired with shell disabled (rc=$RC)" "$OUT"; fi

run ct02 elevated true "{\"blocked\": $SUBPROC}"
if ran && ! fires; then pass CT-02 "every separate-process language blocked: does not fire"
else fail CT-02 "fired with every separate-process language blocked (rc=$RC)" "$OUT"; fi

run ct03 elevated true '{"allowed": ["javascript", "sql"]}'
if ran && ! fires; then pass CT-03 "allowed only javascript and sql: does not fire"
else fail CT-03 "fired with only in-process languages allowed (rc=$RC)" "$OUT"; fi

run ct04 elevated true '{"allowed": ["javascript", "node"]}'
if ran && fires; then pass CT-04c "CONTROL: allowed node (a subprocess runtime): fires"
else fail CT-04c "did not fire with node allowed (rc=$RC)" "$OUT"; fi

# Does this build run Python in-process? Under shell off, only an in-process
# executor runs at all.
pd="$W/pyprobe"; mkdir -p "$pd"
printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"shell": {"enabled": false}}}\n' > "$pd/govern.json"
printf 'main {\n    let r = <<python\n6 * 7\n>>\n    print("PY=" + string(r))\n}\n' > "$pd/p.naab"
PYOUT=$(cd "$pd" && timeout 60s "$NAAB" p.naab 2>&1) || true
if grep -q "PY=42" <<<"$PYOUT"; then PY_INPROC=1
elif grep -qiE "separate process|shell is disabled|not available|refus" <<<"$PYOUT"; then PY_INPROC=0
else PY_INPROC=""; fi
run ct05 elevated true '{"allowed": ["python"]}'
if [ -z "$PY_INPROC" ]; then unm CT-05 "could not tell whether this build embeds Python"
elif [ "$PY_INPROC" = 1 ] && ran && ! fires; then pass CT-05 "python embedded here, so allowing it does not fire"
elif [ "$PY_INPROC" = 0 ] && ran && fires; then pass CT-05 "python is a subprocess here, so allowing it fires"
else fail CT-05 "CONTRA-013 disagreed with how this build runs Python (inproc=$PY_INPROC, rc=$RC)" "$OUT"; fi

run ct06 restricted true '{}'
if ran && ! fires; then pass CT-06c "CONTROL: sandbox restricted: does not fire"
else fail CT-06c "fired under restricted (rc=$RC)" "$OUT"; fi

CT_ABI="$(ll_abi "$NAAB")"
if ll_control_usable "$NAAB"; then
    R13_PREFIX="python3 $LL_NOLL" run ct07 elevated true '{}'
    C13=$(grep -A6 "CONTRA-013" <<<"$OUT")
    if grep -q "dir_fd" <<<"$C13" && ! grep -q "embedded Python executor only" <<<"$C13"; then
        pass CT-07 "without Landlock: CONTRA-013 names what the embedded Python check does not see"
    else fail CT-07 "without Landlock: CONTRA-013's text does not name the embedded check's gaps" "$C13"; fi
else
    unm CT-07 "no_landlock.py cannot remove Landlock here"
fi
if [ -n "$CT_ABI" ] && [ "$CT_ABI" -ge 3 ]; then
    run ct07l elevated true '{}'
    C13=$(grep -A8 "CONTRA-013" <<<"$OUT")
    if grep -q "thread embedded Python runs on" <<<"$C13" && grep -q "hard link" <<<"$C13" && ! grep -q "dir_fd" <<<"$C13"; then
        pass CT-07L "with Landlock ABI $CT_ABI: CONTRA-013 names the confined Python thread and what Landlock cannot express"
    else fail CT-07L "with Landlock: CONTRA-013's text is not the confined one" "$C13"; fi
else
    unm CT-07L "no Landlock ABI 3+ here"
fi

echo "=== CONTRA-015: filesystem.mode and network.enabled do not reach a separate-process language ==="
# run15 ID SANDBOX SHELL FS_MODE NETWORK [LANGUAGES_JSON]
run15() {
    local d="$W/$1"; mkdir -p "$d"
    printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "%s"},
 "capabilities": {"shell": {"enabled": %s}, "filesystem": {"mode": "%s"}, "network": {"enabled": %s}},
 "languages": %s}\n' "$2" "$3" "$4" "$5" "${6:-"{}"}" > "$d/govern.json"
    printf 'main {\n    print("RAN=ok")\n}\n' > "$d/p.naab"
    # R15_PREFIX: empty, or the no_landlock.py invocation
    RC=0; OUT=$(cd "$d" && timeout 60s ${R15_PREFIX:-} "$NAAB" p.naab 2>&1) || RC=$?
}
LL_ABI="$(ll_abi "$NAAB")"
NL_OK=0; ll_control_usable "$NAAB" && NL_OK=1
NLP="python3 $LL_NOLL"
fires15() { grep -q "CONTRA-015" <<<"$OUT"; }

run15 cf00 elevated true write true
if ran && ! fires15; then pass CF-00c "CONTROL: defaults (mode write, network on): does not fire"
else fail CF-00c "fired, or did not run, under the defaults (rc=$RC)" "$OUT"; fi

if [ "$NL_OK" = 1 ]; then
    R15_PREFIX="$NLP" run15 cf01 elevated true read true
    if ran && fires15 && grep -q 'filesystem.mode "read"' <<<"$OUT"; then pass CF-01 "without Landlock: mode read with shell on fires, naming the mode"
    else fail CF-01 "without Landlock: did not fire (or did not name the mode) under mode read (rc=$RC)" "$OUT"; fi
    R15_PREFIX="$NLP" run15 cf01b elevated true none true
    if ran && fires15; then pass CF-01b "without Landlock: mode none with shell on fires"
    else fail CF-01b "without Landlock: did not fire under mode none (rc=$RC)" "$OUT"; fi
else
    unm CF-01 "no_landlock.py cannot remove Landlock here"; unm CF-01b "no_landlock.py cannot remove Landlock here"
fi
if [ -n "$LL_ABI" ] && [ "$LL_ABI" -ge 3 ]; then
    run15 cf01 elevated true read true
    if ran && ! fires15; then pass CF-01L "with Landlock ABI $LL_ABI: mode read does not fire (the mode is enforced on the child)"
    else fail CF-01L "with Landlock ABI $LL_ABI: CONTRA-015 still names mode read (rc=$RC)" "$OUT"; fi
    run15 cf01b elevated true none true
    if ran && ! fires15; then pass CF-01bL "with Landlock ABI $LL_ABI: mode none does not fire"
    else fail CF-01bL "with Landlock ABI $LL_ABI: CONTRA-015 still names mode none (rc=$RC)" "$OUT"; fi
else
    unm CF-01L "no Landlock ABI 3+ here (${LL_ABI:-none})"; unm CF-01bL "no Landlock ABI 3+ here (${LL_ABI:-none})"
fi

run15 cf02 elevated true write false
if ran && fires15 && grep -q 'network.enabled false' <<<"$OUT"; then pass CF-02 "network off with shell on: fires, naming the network"
else fail CF-02 "did not fire (or did not name the network) with network off (rc=$RC)" "$OUT"; fi

run15 cf03 elevated false read false
if ran && ! fires15; then pass CF-03 "shell disabled: does not fire"
else fail CF-03 "fired with shell disabled (rc=$RC)" "$OUT"; fi

run15 cf04 restricted true read false
if ran && ! fires15; then pass CF-04 "sandbox restricted: does not fire"
else fail CF-04 "fired under restricted (rc=$RC)" "$OUT"; fi

run15 cf05 elevated true read false '{"allowed": ["javascript", "sql"]}'
if ran && ! fires15; then pass CF-05 "only in-process languages allowed: does not fire"
else fail CF-05 "fired with only in-process languages allowed (rc=$RC)" "$OUT"; fi

# CF-06: the warning's claim, observed without Landlock. A shell block writes a
# marker under mode "read"; NAAb's own file.write is refused in the same
# config. CF-06L: with Landlock the same write is refused while the block runs.
d="$W/cf06"; mkdir -p "$d"
printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "read"}}}\n' > "$d/govern.json"
printf 'main {\n    let r = <<sh\necho SH > sh_marker.txt 2>/dev/null\necho "SH_""RAN"\n>>\n    print(r)\n    print("SH_DONE")\n}\n' > "$d/sh.naab"
printf 'use file\nmain {\n    file.write("naab_marker.txt", "N")\n    print("NAAB_WROTE")\n}\n' > "$d/nf.naab"
NFRC=0; NFOUT=$(cd "$d" && timeout 60s "$NAAB" nf.naab 2>&1) || NFRC=$?
if [ "$NL_OK" = 1 ]; then
    SHOUT=$(cd "$d" && timeout 60s $NLP "$NAAB" sh.naab 2>&1)
    if ! grep -q "SH_DONE" <<<"$SHOUT"; then
        unm CF-06 "the shell block did not run here (no shell executor?): the claim cannot be observed"
    elif [ -e "$d/sh_marker.txt" ] && [ ! -e "$d/naab_marker.txt" ] && [ "$NFRC" -ne 0 ]; then
        pass CF-06 "PINNED, without Landlock: under mode read a <<sh>> block wrote its file while file.write was refused (rc=$NFRC)"
    else
        fail CF-06 "without Landlock the claim changed: sh_marker=$([ -e "$d/sh_marker.txt" ] && echo written || echo absent), file.write rc=$NFRC -- update CONTRA-015's text and this arm" "$SHOUT"
    fi
else
    unm CF-06 "no_landlock.py cannot remove Landlock here"
fi
C_WROTE=no; [ -e "$d/sh_marker.txt" ] && C_WROTE=yes
rm -f "$d/sh_marker.txt"
if [ -n "$LL_ABI" ] && [ "$LL_ABI" -ge 3 ]; then
    SHOUT=$(cd "$d" && timeout 60s "$NAAB" sh.naab 2>&1)
    if ! grep -q "SH_RAN" <<<"$SHOUT"; then fail CF-06L "with Landlock the shell block did not run" "$SHOUT"
    elif [ -e "$d/sh_marker.txt" ]; then fail CF-06L "with Landlock a <<sh>> block wrote under mode read" "$SHOUT"
    elif [ "$C_WROTE" != yes ]; then unm CF-06L "the refusal is not shown to be Landlock's: without it the block did not write either"
    else pass CF-06L "with Landlock ABI $LL_ABI a <<sh>> write under mode read is refused (the block ran); without it, it lands"; fi
else
    unm CF-06L "no Landlock ABI 3+ here (${LL_ABI:-none})"
fi

run15 cf07 elevated true read false
C15=$(grep -A6 "CONTRA-015" <<<"$OUT")
if fires15 && ! grep -qE "has no effect|unknown enforcement level|not a setting the engine reads|not enforced|no check enforces" <<<"$C15"; then
    pass CF-07 "CONTRA-015's text names a reach, with none of the dead-setting phrases"
else fail CF-07 "CONTRA-015 did not fire, or its text reads as a dead-setting warning" "$C15"; fi

echo ""
echo "PASS=$PASS FAIL=$FAIL UNMEASURABLE=$UNM"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
