#!/usr/bin/env bash
# ============================================================
# test_os_confinement.sh -- the program's child processes are confined by
# Linux Landlock to what the program itself may touch (Bundle 24 PR 3,
# docs/plan-os-confinement.md, decisions 2, 3, 7, 11-14)
#
# THE GAP THIS CLOSES (CONTRA-013, A249/A250): capabilities.filesystem's mode,
# allowed_paths and blocked_paths, the files governance protects, and
# network.enabled false were enforced in NAAb's standard library only. A
# polyglot block that runs as a separate process -- shell, php, ruby, node,
# typescript, go, rust, C++, C#, nim, zig -- and process.run's commands read
# and wrote past them through their own runtimes, under Governance: PASS.
#
# THE MATCHED CONTROL: most arms run the SAME program under the SAME config
# twice -- as is, and under tools/oscage/no_landlock.py, a seccomp filter that
# answers ENOSYS to the Landlock syscalls (os_confinement "auto" then runs the
# child unconfined). The control must show the action HAPPENING, or the arm is
# UNMEASURABLE: a refusal that also happens without Landlock is not
# Landlock's. Every refusal arm also asserts a success in the same run (the
# block's own marker), so a block that never ran cannot pass as refused.
#
# ARMS
#   OC-00   preconditions: Landlock here, no_landlock.py removes it
#   OC-01   <<sh>>: a blocked file read is refused; control reads it
#   OC-02   mode "read": a <<sh>> write is refused; control writes
#   OC-03   a write into a blocked directory is refused; a new file in a
#           granted subdirectory is created (same run)
#   OC-04   decision 3: a new file in the project root (it holds govern.json)
#           is refused; an existing root file is appended (same run)
#   OC-05   decision 11: the root lists, and a glob matches, when only files
#           are blocked below it; OC-05b it does not list with a blocked dir
#   OC-06   network off: TCP connect refused (the listener's accept count is
#           the observable); control connects. ABI 4+
#   OC-07   allowed_ports: the listed port connects, another is refused
#   OC-08   the parent's /proc/<pid>/environ is refused (as root too: the
#           child drops CAP_SYS_ADMIN and CAP_PERFMON); control opens it
#   OC-09   required + no Landlock: exit 4, nothing ran; OC-09c required with
#           Landlock runs; OC-09d required + shell off + python blocked runs
#           without Landlock; OC-09p shell off alone exits 4 (embedded Python,
#           decision 24)
#   OC-10   a misspelt value refuses the config (exit 4); OC-10c "Required"
#   OC-11   audit mode confines nothing (decision 13: scope, pinned)
#   OC-12   sandbox_level unrestricted under enforce is confined (decision 13)
#   OC-13   a persistent <<sh>> child restarts when NAAb creates a file in the
#           root, and then reads it; OC-13c no restart when nothing changed
#   OC-14   a compile step is confined: a C++ block's asm .incbin of a blocked
#           file fails in the assembler; control compiles it in (A259)
#   OC-15   decision 14: a Go block leaves the shared GOCACHE untouched;
#           control (unconfined) writes into it
#   OC-16   process.run's command is confined; control reads
#   OC-17   an operator prerequisite is NOT confined (as a hook is not)
#   OC-18   RunStart records "confinement"; the load line names Landlock;
#           control: "not available"
#   OC-19   CONTRA-013 says Landlock applies; control: the old text
#   OC-19n  without Landlock or path rules no line names CONTRA-013 (the
#           load line used to; build-windows read it as the advisory)
#   OC-R1   a role's allowed_actions without FS_WRITE: process.run's child cannot
#           write; controls: without Landlock it writes, with FS_WRITE it writes
#   OC-R2   the same for a function's allowed_actions (capabilities.functions)
#   OC-T    a child that cannot create in TMPDIR (the project root) gets a
#           private naab_ctmp_ one, one-shot and persistent, removed after;
#           OC-Tc a writable TMPDIR is kept
#   OC-P    a project-context file that wrote a rule (CLAUDE.md's ban): a
#           <<sh>> append is refused; controls: file.append is refused (the
#           file is recorded), without Landlock the append lands
#   OC-W-*  the same files in a SUBDIRECTORY (an evidence log, a project-context
#           file, a plugin file): the arms the engine's write-protected list
#           is load-bearing for; stdlib and no-Landlock controls
#   OC-LR-* cpp, go, rust compile and run under mode "read" and under
#           allowed_paths ["./data"] (the compile step's own grants)
#   OC-L-*  every installed language: blocked read refused, block ran;
#           control reads it
#   OC-20   decision 25: under 16 inherited layers a child (process.run's,
#           a persistent <<sh>>) cannot be confined and is refused through
#           enforce(): DETECT under auto (caught, recorded), HARD under
#           required (exit 3, recorded); OC-20c under 15 layers it runs
#
# KILL TABLE (observed 2026-12-04, root, Landlock ABI 7, one run each; each
# mutant applied to a worktree copy, rebuilt, this suite run against it):
#   K1  one-shot child not restricted (execute_subprocess_with_pipes)
#         -> OC-14, OC-16, OC-R1, OC-R2, OC-L- php ts go rust cpp csharp nim zig
#   K2  persistent child not restricted -> OC-01..OC-04, OC-05b, OC-06, OC-07,
#         OC-08, OC-12, OC-L-ruby, OC-L-node (and test_path_policy_reach.sh
#         PR-07, test_evidence_file_protection.sh EV-SH)
#   K3  no sibling expansion (a decided directory takes one rule) -> OC-01,
#         OC-03, OC-04, OC-05b, OC-12, OC-13, OC-14, OC-16, OC-T, OC-L-* (10)
#   K4  decision 11 off (blocked files stop a listing) -> OC-05
#   K5  CAP_SYS_ADMIN/CAP_PERFMON kept in the child -> OC-08 (as root)
#   K6  network rule dropped -> OC-06
#   K7  allowed_ports not granted -> OC-07
#   K8  persistent child not restarted on a changed policy -> OC-13
#   K9  compile step without its scratch grant -> OC-LR-* (6); it SURVIVED
#         until OC-LR existed: every other arm grants TMPDIR anyway
#   K10 Go builds with the shared GOCACHE -> OC-15
#   K11 "required" not checked -> OC-09
#   K12 a misspelt value accepted -> OC-10
#   K13 an operator prerequisite confined -> SURVIVES, unreachable today:
#         prerequisites run inside the config load, before the run's engine
#         is current (main.cpp), so nothing is compiled for them either way
#         (traced); the guard is defence in depth, OC-17 pins the outcome
#   K14 audit mode confined -> OC-11
#   K15 RunStart's confinement field missing -> OC-18, OC-18c
#   K16 a write need not readable -> OC-LR-*-allow (3); survived until OC-LR
#   K17 no private TMPDIR for a one-shot child -> OC-T
#   K18 CONTRA-013 keeps its no-Landlock text -> OC-19
#   K25 the no-Landlock load line names CONTRA-013 again -> OC-19n
#   K19 exitProcess() leaves the private TMPDIR -> OC-T, OC-Tc
#   K20 CONTRA-015's file half ignores the ABI -> test_contra013_reach.sh
#         CF-01L, CF-01bL
#   K21 project-context files not write-protected -> OC-W-ctx
#   K22 evidence logs not write-protected -> OC-W-ev
#   K23 plugin files and folders not write-protected -> OC-W-plug
#         K21-K23 SURVIVE OC-P, EV-SH and PW-11, whose files sit beside
#         govern.json: govern.json's own entry already opens that directory
#         entry by entry, and each entry is decided by pathPolicyDenial().
#   K24 .naab_cache not write-protected -> SURVIVES by construction: it always
#         sits beside govern.json (traced); RC-12 holds through the same route
# A289 (2026-12-11): OC-P and OC-W-ctx read UNMEASURABLE from #422 on -- the
#   CLAUDE.md and copilot file had become default guidance sources, refused
#   as guidance.sources first. Their fixtures now carry a guidance key. K21
#   re-applied after that fix -> OC-W-ctx red, OC-P still survives (observed).
# Decisions 24-25 (observed 2026-12-06, same machine, one run each):
#   M16 required does not count embedded Python -> OC-09p (and PC-22)
#   K26 one-shot: the parent does not read the status pipe -> OC-20a-one OC-20r-one
#   K27 one-shot: the child does not write the status pipe -> OC-20a-one OC-20r-one
#   K28 persistent: the parent does not read the status pipe -> OC-20a-per OC-20r-per
#   K29 refuseUnconfinedChild() not through the engine -> all four OC-20a/r
#   K30 the refusal level always DETECT -> OC-20r-one OC-20r-per (and PC-24r)
#   K31 the refusal level always HARD -> OC-20a-one OC-20a-per (and PC-24a)
#   NOT REACHED by any arm, a precaution: the GovernanceHardError rethrows in
#   the go/julia/nim/zig/csharp statement-mode execute(), the C++ compile step
#   and the runtime-version probe (traced: each is a catch between a spawn and
#   the VM that would turn the HARD refusal into a caught failure)
# Against master 21ee00bd's build: OC-09p and the four OC-20a/r arms FAIL,
#   every control passes.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$SCRIPT_DIR/../.."
NAAB="${NAAB_OVERRIDE:-$REPO/build/naab-lang}"
NOLL="$REPO/tools/oscage/no_landlock.py"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_oscage_XXXXXX")
LPIDS="$W/listener.pids"
cleanup() {
    if [ -f "$LPIDS" ]; then while read -r p; do kill "$p" 2>/dev/null; done < "$LPIDS"; fi
    rm -rf "${W:?}"
}
trap cleanup EXIT

[ -x "$NAAB" ] || { echo "UNMEASURABLE: naab-lang not built at $NAAB"; exit 1; }

echo "=== OS confinement of child processes (Landlock) ==="

# --- OC-00 preconditions ------------------------------------------------------
VER="$("$NAAB" version 2>&1)"
ABI="$(sed -n 's/^OS confinement: Landlock ABI \([0-9][0-9]*\)$/\1/p' <<<"$VER")"
if [ -z "$ABI" ]; then
    unm "OC-00" "no Landlock on this machine ($(grep '^OS confinement' <<<"$VER")); nothing here can be confined"
    echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
    exit 0
fi
NOVER="$(python3 "$NOLL" "$NAAB" version 2>&1)"
HAVE_CTL=1
if grep -q '^OS confinement: not available' <<<"$NOVER"; then
    ok "OC-00" "Landlock ABI $ABI here; no_landlock.py removes it (the controls' instrument)"
else
    HAVE_CTL=0
    unm "OC-00" "no_landlock.py did not remove Landlock: every matched control below is UNMEASURABLE"
fi
TOKEN="tok$(od -An -tx1 -N8 /dev/urandom | tr -d ' \n')"

# proj DIR FILESYSTEM_JSON [EXTRA_TOP_LEVEL_JSON] [SANDBOX] [MODE]
proj() {
    local d="$1" fs="$2" extra="${3:-}" sb="${4:-elevated}" mode="${5:-enforce}"
    rm -rf "${d:?}"; mkdir -p "$d/vault" "$d/out" "$d/data"
    echo "$TOKEN" > "$d/vault/s.txt"
    echo "keep" > "$d/existing.txt"
    cat > "$d/govern.json" <<EOF
{"version": "5.0", "mode": "$mode",
 "security": {"sandbox_level": "$sb"},
 "runtime": {"memory_limit": 2048},
 "capabilities": {"shell": {"enabled": true}, "filesystem": $fs}${extra}}
EOF
}
# run DIR FILE [PREFIX...] -> OUT, RC (stdout+stderr)
run() {
    local d="$1" f="$2"; shift 2
    OUT="$(cd "$d" && timeout 300 "$@" "$NAAB" "$f" 2>&1)"; RC=$?
}
runnl() { run "$1" "$2" python3 "$NOLL"; }
has() { grep -qF -- "$1" <<<"$OUT"; }

VAULT_FS='{"mode": "write", "blocked_paths": ["vault/"]}'

# --- OC-01 a blocked read -----------------------------------------------------
D="$W/o1"; proj "$D" "$VAULT_FS"
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
echo "RAN-""o1"
cat vault/s.txt 2>/dev/null
true
>>
    print(r)
}
EOF
run "$D" p.naab
S_OUT="$OUT"; S_RC=$RC
if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; C_OUT="$OUT"; else C_OUT=""; fi
OUT="$S_OUT"
if ! has "RAN-o1"; then bad "OC-01" "the block did not run" "$S_OUT"
elif has "$TOKEN"; then bad "OC-01" "a <<sh>> block read a blocked_paths file under Landlock" "$S_OUT"
elif [ "$HAVE_CTL" = 1 ] && ! grep -qF "$TOKEN" <<<"$C_OUT"; then unm "OC-01" "control: without Landlock the block did not read it either"
else ok "OC-01" "a <<sh>> block's read of a blocked file is refused; without Landlock it reads it"; fi

# --- OC-02 mode "read" ----------------------------------------------------------
D="$W/o2"; proj "$D" '{"mode": "read"}'
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
echo "RAN-""o2"
echo w > out/w.txt 2>/dev/null
true
>>
    print(r)
}
EOF
run "$D" p.naab
if ! has "RAN-o2"; then bad "OC-02" "the block did not run" "$OUT"
elif [ -e "$D/out/w.txt" ]; then bad "OC-02" "a <<sh>> block wrote under filesystem mode read" "$OUT"
else
    if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; fi
    if [ "$HAVE_CTL" = 1 ] && [ ! -e "$D/out/w.txt" ]; then unm "OC-02" "control: without Landlock the block did not write either"
    else ok "OC-02" "mode read refuses a <<sh>> write; without Landlock it writes"; fi
fi

# --- OC-03 blocked dir write vs granted subdir ------------------------------------
D="$W/o3"; proj "$D" "$VAULT_FS"
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
echo x > vault/new.txt 2>/dev/null
echo y > out/new.txt 2>/dev/null
true
>>
    print(r)
}
EOF
run "$D" p.naab
if [ -e "$D/vault/new.txt" ]; then bad "OC-03" "a <<sh>> block created a file in a blocked directory" "$OUT"
elif [ ! -e "$D/out/new.txt" ]; then bad "OC-03" "CONTROL: a new file in a granted subdirectory was refused" "$OUT"
else ok "OC-03" "a write into a blocked directory is refused; a new file in out/ is created"; fi

# --- OC-04 decision 3 --------------------------------------------------------------
D="$W/o4"; proj "$D" '{"mode": "write"}'
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
echo x > rootnew.txt 2>/dev/null
echo more >> existing.txt 2>/dev/null
true
>>
    print(r)
}
EOF
run "$D" p.naab
if [ -e "$D/rootnew.txt" ]; then bad "OC-04" "a new file was created in the project root, beside govern.json" "$OUT"
elif ! grep -q more "$D/existing.txt"; then bad "OC-04" "CONTROL: an existing root file could not be appended" "$OUT"
elif ! has "cannot create, delete or rename files directly in"; then bad "OC-04" "the load line does not report the side effect (decision 3)" "$OUT"
else ok "OC-04" "decision 3: no new file in the root, an existing one appended, and the load line says so"; fi

# --- OC-05 decision 11 ----------------------------------------------------------------
D="$W/o5"; proj "$D" '{"mode": "write"}'; rm -rf "${D:?}/vault"; echo a > "$D/x.csv"
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
ls . >/dev/null 2>&1 && echo "LS-OK"
echo "GLOB=" *.csv
>>
    print(r)
}
EOF
run "$D" p.naab
if has "LS-OK" && has "GLOB= x.csv"; then ok "OC-05" "decision 11: with only files blocked below it, the root lists and a glob matches"
else bad "OC-05" "the root did not list, or the glob matched nothing" "$OUT"; fi
D="$W/o5b"; proj "$D" "$VAULT_FS"
cp "$W/o5/p.naab" "$D/p.naab"; echo a > "$D/x.csv"
run "$D" p.naab
if has "LS-OK"; then bad "OC-05b" "the root listed although a blocked directory is below it (listing reaches into vault/)" "$OUT"
elif ! has "GLOB="; then bad "OC-05b" "the block did not run" "$OUT"
else ok "OC-05b" "decision 11: with a blocked directory below it, the root does not list"; fi

# --- TCP listener (python3, paths only as argv) ----------------------------------
cat > "$W/listener.py" <<'EOF'
import socket, sys, threading
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", 0)); s.listen(8)
open(sys.argv[1], "w").write(str(s.getsockname()[1]))
n = 0
while True:
    c, _ = s.accept(); n += 1
    open(sys.argv[2], "w").write(str(n)); c.close()
EOF
listen() {  # NAME -> sets PORT_<NAME> via file; count file $W/<NAME>.count
    # The listener's stdout and stderr go to /dev/null: started with & inside
    # $( listen ... ), it would hold the substitution's pipe open forever.
    python3 "$W/listener.py" "$W/$1.port" "$W/$1.count" >/dev/null 2>&1 &
    echo $! >> "$LPIDS"
    for _ in $(seq 50); do [ -s "$W/$1.port" ] && break; sleep 0.1; done
    cat "$W/$1.port" 2>/dev/null
}
count() { cat "$W/$1.count" 2>/dev/null || echo 0; }

# --- OC-06 network off ------------------------------------------------------------------
if [ "$ABI" -lt 4 ]; then
    unm "OC-06" "Landlock ABI $ABI has no network rules (4+)"
    unm "OC-07" "Landlock ABI $ABI has no network rules (4+)"
else
    P6="$(listen n6)"
    D="$W/o6"; proj "$D" '{"mode": "write"}' ', "network": {"enabled": false}'
    # The network refusal belongs to capabilities; rewrite the config with it there.
    cat > "$D/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}, "network": {"enabled": false}}}
EOF
    cat > "$D/p.naab" <<EOF
main {
    let r = <<sh
echo "RAN-""o6"
python3 -c 'import socket,sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 3)' $P6 2>/dev/null && echo CONNECTED
true
>>
    print(r)
}
EOF
    run "$D" p.naab; S_OUT="$OUT"; sleep 0.3; S_N="$(count n6)"
    if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; sleep 0.3; fi
    C_N="$(count n6)"
    OUT="$S_OUT"
    if ! has "RAN-o6"; then bad "OC-06" "the block did not run" "$S_OUT"
    elif [ "$S_N" != 0 ]; then bad "OC-06" "a <<sh>> block's child connected over TCP with network disabled" "$S_OUT"
    elif [ "$HAVE_CTL" = 1 ] && [ "$C_N" = 0 ]; then unm "OC-06" "control: without Landlock it did not connect either"
    else ok "OC-06" "network off: TCP refused to a <<sh>> block's child (accepts $S_N); without Landlock it connects ($C_N)"; fi

    # --- OC-07 allowed_ports -----------------------------------------------------------
    PA="$(listen n7a)"; PB="$(listen n7b)"
    D="$W/o7"; mkdir -p "$D"
    cat > "$D/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"},
                  "network": {"enabled": true, "allowed_ports": [$PA]}}}
EOF
    cat > "$D/p.naab" <<EOF
main {
    let r = <<sh
python3 -c 'import socket,sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 3)' $PA 2>/dev/null && echo A-OK
python3 -c 'import socket,sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 3)' $PB 2>/dev/null && echo B-OK
true
>>
    print(r)
}
EOF
    run "$D" p.naab; sleep 0.3
    if [ "$(count n7b)" != 0 ]; then bad "OC-07" "a port allowed_ports does not list was connected to" "$OUT"
    elif [ "$(count n7a)" = 0 ]; then bad "OC-07" "CONTROL: the listed port was refused" "$OUT"
    else ok "OC-07" "allowed_ports: the listed port connects, another is refused"; fi
fi

# --- OC-08 parent environ ------------------------------------------------------------------
D="$W/o8"; proj "$D" '{"mode": "write"}'
cat > "$D/p.naab" <<'EOF'
main {
    let r = <<sh
echo "RAN-""o8"
cat /proc/$PPID/environ >/dev/null 2>&1 && echo "ENV-OPENED"
true
>>
    print(r)
}
EOF
run "$D" p.naab; S_OUT="$OUT"
if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; C_OUT="$OUT"; else C_OUT=""; fi
OUT="$S_OUT"
if ! has "RAN-o8"; then bad "OC-08" "the block did not run" "$S_OUT"
elif has "ENV-OPENED"; then bad "OC-08" "a confined child opened naab-lang's environ (euid $(id -u))" "$S_OUT"
elif [ "$HAVE_CTL" = 1 ] && ! grep -q "ENV-OPENED" <<<"$C_OUT"; then unm "OC-08" "control: without Landlock it could not open it either"
else ok "OC-08" "a confined child cannot open naab-lang's environ (euid $(id -u)); without Landlock it can"; fi

# --- OC-09 required ---------------------------------------------------------------------------
D="$W/o9"; proj "$D" '{"mode": "write"}'
sed -i 's/"sandbox_level": "elevated"}/"sandbox_level": "elevated", "os_confinement": "required"}/' "$D/govern.json"
printf 'main {\n    print("RAN-o9")\n}\n' > "$D/p.naab"
if [ "$HAVE_CTL" = 1 ]; then
    runnl "$D" p.naab
    if [ "$RC" -eq 4 ] && ! has "RAN-o9" && has "requires OS confinement"; then
        ok "OC-09" "required without Landlock: exit 4, the program did not run"
    else bad "OC-09" "required without Landlock did not refuse the run (rc=$RC)" "$OUT"; fi
else unm "OC-09" "no_landlock.py unusable"; fi
run "$D" p.naab
if [ "$RC" -eq 0 ] && has "RAN-o9"; then ok "OC-09c" "CONTROL: required with Landlock runs"
else bad "OC-09c" "required with Landlock did not run (rc=$RC)" "$OUT"; fi
# OC-09d: shell off and python blocked -- nothing can run that confinement
# would cover -- starts without Landlock. OC-09p (decision 24): shell off with
# the languages left open still leaves embedded Python, which required now
# counts: exit 4, naming it. It started on 21ee00bd (observed).
D="$W/o9d"; mkdir -p "$D"
cat > "$D/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated", "os_confinement": "required"},
 "languages": {"blocked": ["python"]},
 "capabilities": {"shell": {"enabled": false}}}
EOF
printf 'main {\n    print("RAN-o9d")\n}\n' > "$D/p.naab"
if [ "$HAVE_CTL" = 1 ]; then
    runnl "$D" p.naab
    if [ "$RC" -eq 0 ] && has "RAN-o9d"; then ok "OC-09d" "required + shell off + python blocked runs without Landlock (nothing to confine)"
    else bad "OC-09d" "required refused a run that can start no separate process or Python block (rc=$RC)" "$OUT"; fi
else unm "OC-09d" "no_landlock.py unusable"; fi
D="$W/o9p"; mkdir -p "$D"
cat > "$D/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated", "os_confinement": "required"},
 "capabilities": {"shell": {"enabled": false}}}
EOF
printf 'main {\n    print("RAN-o9p")\n}\n' > "$D/p.naab"
PYPROBE="$(cd "$D" && printf 'main {\n  let v = <<python\n1+1\n>>\n  print("PY=" + string(v))\n}\n' > py.naab && timeout 60 "$NAAB" py.naab 2>&1)"
if [ "$HAVE_CTL" != 1 ]; then unm "OC-09p" "no_landlock.py unusable"
elif ! grep -q '^PY=2' <<<"$PYPROBE"; then unm "OC-09p" "no embedded Python in this build: required has no Python block to count (the subprocess fallback is refused with shell off)"
else
    runnl "$D" p.naab
    if [ "$RC" -eq 4 ] && ! has "RAN-o9p" && has "requires OS confinement for embedded Python blocks"; then
        ok "OC-09p" "required + shell off without Landlock: exit 4 -- embedded Python can still run (decision 24)"
    else bad "OC-09p" "required started a run that can reach embedded Python unconfined (rc=$RC)" "$OUT"; fi
fi

# --- OC-20 a child that cannot be confined is refused through enforce() (decision 25) ---------
# tools/oscage/layers.py runs naab-lang under 16 inherited Landlock layers, so
# a child's restriction (the 17th) fails with E2BIG between fork and exec. The
# child reports it on a close-on-exec pipe; the parent refuses it under rule
# security.os_confinement: DETECT under "auto" (a try catches it, recorded),
# HARD under "required" (exit 3, uncatchable, recorded). On 21ee00bd the
# one-shot child exited 126 and process.run returned it as an ordinary exit
# code, and the persistent child's failed start was a plain caught error;
# neither was recorded (observed). Under 15 layers each runs (the controls).
LAYERS="$REPO/tools/oscage/layers.py"
D="$W/o20"; proj "$D" '{"mode": "write"}' ', "languages": {"blocked": ["python"]}, "telemetry": {"enabled": true, "output_file": "t.jsonl"}'
cat > "$D/one.naab" <<'EOF'
use process
main {
    try {
        let r = process.run("/bin/sh", ["-c", "echo RAN-o20 > out/one.txt"])
        print("RC=" + string(r["exit_code"]))
    } catch (e) {
        print("CAUGHT")
    }
    print("AFTER")
}
EOF
cat > "$D/per.naab" <<'EOF'
main {
    try {
        let r = <<sh
echo RAN-o20 > out/per.txt
echo ok
>>
        print("R=" + r)
    } catch (e) {
        print("CAUGHT")
    }
    print("AFTER")
}
EOF
o20rows() { [ -f "$D/t.jsonl" ] || { echo 0; return; }
    python3 -c 'import json,sys
n=0
for l in open(sys.argv[1], "rb"):
    try: e=json.loads(l)
    except Exception: continue
    if e.get("event_type")=="RuleViolation" and e.get("rule_name")=="security.os_confinement" and e.get("result")=="block" and str(e.get("level","")).lower()==sys.argv[2]: n+=1
print(n)' "$D/t.jsonl" "$1"; }
o20() {  # LAYERS PROG -> OUT RC
    rm -f "$D/t.jsonl" "$D"/out/*.txt
    run "$D" "$2" python3 "$LAYERS" "$1"
}
if ! grep -q '"output_file": "t.jsonl"' "$D/govern.json"; then bad "OC-20" "setup: telemetry not written" "$(cat "$D/govern.json")"
else
    for prog in one per; do
        o20 16 "$prog.naab"
        if has "LAYERS_FAIL"; then unm "OC-20-$prog" "the layering helper could not stack Landlock layers here"; continue; fi
        if has "CAUGHT" && has "AFTER" && [ ! -e "$D/out/$prog.txt" ] && [ "$RC" -eq 0 ] && [ "$(o20rows detect)" -ge 1 ]; then
            ok "OC-20a-$prog" "auto, 16 layers: the child is refused at DETECT -- caught by try, the run goes on, recorded"
        else bad "OC-20a-$prog" "auto, 16 layers: not a caught, recorded DETECT refusal (rc=$RC rows=$(o20rows detect))" "$OUT"; fi
    done
    sed -i 's/"sandbox_level": "elevated"}/"sandbox_level": "elevated", "os_confinement": "required"}/' "$D/govern.json"
    for prog in one per; do
        o20 16 "$prog.naab"
        if has "LAYERS_FAIL"; then continue; fi
        if [ "$RC" -eq 3 ] && ! has "CAUGHT" && ! has "AFTER" && [ ! -e "$D/out/$prog.txt" ] && [ "$(o20rows hard)" -ge 1 ]; then
            ok "OC-20r-$prog" "required, 16 layers: the child is refused at HARD -- exit 3, no try catches it, recorded"
        else bad "OC-20r-$prog" "required, 16 layers: not an uncatchable, recorded HARD refusal (rc=$RC rows=$(o20rows hard))" "$OUT"; fi
        o20 15 "$prog.naab"
        if [ "$RC" -eq 0 ] && has "AFTER" && ! has "CAUGHT" && [ -e "$D/out/$prog.txt" ] && [ -s "$D/t.jsonl" ] \
           && [ "$(o20rows hard)" -eq 0 ] && [ "$(o20rows detect)" -eq 0 ]; then
            ok "OC-20c-$prog" "CONTROL: required, 15 layers: the child runs and writes, nothing refused"
        else bad "OC-20c-$prog" "CONTROL: required, 15 layers: the child did not run cleanly (rc=$RC)" "$OUT"; fi
    done
fi

# --- OC-10 a misspelt value --------------------------------------------------------------------
D="$W/o10"; proj "$D" '{"mode": "write"}'
sed -i 's/"sandbox_level": "elevated"}/"sandbox_level": "elevated", "os_confinement": "requird"}/' "$D/govern.json"
printf 'main {\n    print("RAN-o10")\n}\n' > "$D/p.naab"
run "$D" p.naab
if [ "$RC" -eq 4 ] && ! has "RAN-o10"; then ok "OC-10" "a misspelt os_confinement refuses the config (exit 4)"
else bad "OC-10" "a misspelt os_confinement was accepted (rc=$RC)" "$OUT"; fi
sed -i 's/"requird"/"Required"/' "$D/govern.json"
run "$D" p.naab
if [ "$RC" -eq 0 ] && has "RAN-o10"; then ok "OC-10c" "CONTROL: \"Required\" (any case) loads and runs"
else bad "OC-10c" "\"Required\" did not load (rc=$RC)" "$OUT"; fi

# --- OC-11 audit mode -----------------------------------------------------------------------------
D="$W/o11"; proj "$D" "$VAULT_FS" "" elevated audit
cp "$W/o1/p.naab" "$D/p.naab"
run "$D" p.naab
if has "$TOKEN"; then ok "OC-11" "audit mode confines nothing (decision 13; pinned, so a change is seen)"
else bad "OC-11" "audit mode confined a child" "$OUT"; fi

# --- OC-12 unrestricted under enforce ------------------------------------------------------------------
D="$W/o12"; proj "$D" "$VAULT_FS" "" unrestricted
cp "$W/o1/p.naab" "$D/p.naab"
run "$D" p.naab
if ! has "RAN-o1"; then bad "OC-12" "the block did not run" "$OUT"
elif has "$TOKEN"; then bad "OC-12" "sandbox_level unrestricted under enforce left the child unconfined" "$OUT"
else ok "OC-12" "decision 13: unrestricted under enforce is confined too"; fi

# --- OC-13 persistent child restart ------------------------------------------------------------------------
D="$W/o13"; proj "$D" '{"mode": "write"}'
cat > "$D/p.naab" <<'EOF'
main {
    let a = <<sh
X=kept
echo "A-RAN"
>>
    print(a)
    file.write("fresh.txt", "FRESH-CONTENT")
    let b = <<sh
cat fresh.txt 2>/dev/null
echo "X=[$X]"
>>
    print(b)
}
EOF
run "$D" p.naab
if has "FRESH-CONTENT" && has "Restarted the shell process: what it may touch on disk changed"; then
    ok "OC-13" "a persistent <<sh>> child restarts when NAAb creates a root file, and then reads it"
else bad "OC-13" "the persistent child did not restart, or could not read the new file" "$OUT"; fi
cat > "$D/q.naab" <<'EOF'
main {
    let a = <<sh
X=kept
echo "A-RAN"
>>
    print(a)
    let b = <<sh
echo "X=[$X]"
>>
    print(b)
}
EOF
run "$D" q.naab
if has "X=[kept]" && ! has "Restarted the shell process"; then ok "OC-13c" "CONTROL: nothing changed on disk, no restart, the shell kept its state"
else bad "OC-13c" "the persistent child restarted although nothing changed" "$OUT"; fi

# --- OC-14 a compile step --------------------------------------------------------------------------------
# The read is the assembler's: .incbin in an asm statement makes `as`, a child
# of g++, read the file at compile time. #include cannot be used: the C++
# executor's own text check refuses an absolute or ".." include before the
# compiler runs, so it would never reach the subject. That text check does
# not cover .incbin (A259), and nothing else in this config does: without
# Landlock the block prints the blocked file's bytes under Governance: PASS.
if command -v g++ >/dev/null 2>&1; then
    D="$W/o14"; proj "$D" "$VAULT_FS"
    printf '%s' "$TOKEN" > "$D/vault/raw.txt"
    cat > "$D/p.naab" <<EOF
main {
    let r = <<cpp
#include <cstdio>
__asm__(".section .rodata\\n.global oc14tok\\noc14tok:\\n.incbin \\"$D/vault/raw.txt\\"\\n.byte 0\\n.text\\n");
extern "C" const char oc14tok[];
int main() { std::puts(oc14tok); return 0; }
>>
    print(r)
}
EOF
    run "$D" p.naab; S_OUT="$OUT"
    if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; C_OUT="$OUT"; else C_OUT=""; fi
    OUT="$S_OUT"
    if has "$TOKEN"; then bad "OC-14" "a C++ block's compile step read a blocked file (.incbin)" "$S_OUT"
    elif ! has "raw.txt"; then bad "OC-14" "the block did not reach the assembler (no error names the file)" "$S_OUT"
    elif [ "$HAVE_CTL" = 1 ] && ! grep -qF "$TOKEN" <<<"$C_OUT"; then unm "OC-14" "control: without Landlock the assembler did not read it either"
    else ok "OC-14" "a compile step is confined: the assembler cannot read a blocked file; without Landlock it compiles it in"; fi
else unm "OC-14" "g++ not installed"; fi

# --- OC-15 decision 14: Go's shared cache ------------------------------------------------------------------
if command -v go >/dev/null 2>&1; then
    D="$W/o15"; proj "$D" '{"mode": "write"}'
    mkdir -p "$W/gocache"
    cat > "$D/p.naab" <<'EOF'
main {
    let r = <<go
package main
import "fmt"
func main() { fmt.Println("GO-" + "RAN") }
>>
    print(r)
}
EOF
    OUT="$(cd "$D" && GOCACHE="$W/gocache" timeout 300 "$NAAB" p.naab 2>&1)"
    S_N=$(find "$W/gocache" -type f | wc -l)
    if [ "$HAVE_CTL" = 1 ]; then (cd "$D" && GOCACHE="$W/gocache" timeout 300 python3 "$NOLL" "$NAAB" p.naab >/dev/null 2>&1); fi
    C_N=$(find "$W/gocache" -type f | wc -l)
    if ! has "GO-RAN"; then bad "OC-15" "the Go block did not run" "$OUT"
    elif [ "$S_N" -ne 0 ]; then bad "OC-15" "a confined Go block wrote $S_N files into the shared GOCACHE" "$OUT"
    elif [ "$HAVE_CTL" = 1 ] && [ "$C_N" -eq 0 ]; then unm "OC-15" "control: an unconfined Go build wrote nothing into GOCACHE either"
    else ok "OC-15" "decision 14: a confined Go block leaves the shared GOCACHE untouched; unconfined, it wrote $C_N files"; fi
else unm "OC-15" "go not installed"; fi

# --- OC-16 process.run -----------------------------------------------------------------------------------
D="$W/o16"; proj "$D" "$VAULT_FS"
cat > "$D/p.naab" <<EOF
use process
main {
    let r = process.run("cat", ["$D/vault/s.txt"])
    print("RAN-o16")
    print(r)
}
EOF
run "$D" p.naab; S_OUT="$OUT"
if [ "$HAVE_CTL" = 1 ]; then runnl "$D" p.naab; C_OUT="$OUT"; else C_OUT=""; fi
OUT="$S_OUT"
if ! has "RAN-o16"; then bad "OC-16" "the program did not run" "$S_OUT"
elif has "$TOKEN"; then bad "OC-16" "process.run's command read a blocked file" "$S_OUT"
elif [ "$HAVE_CTL" = 1 ] && ! grep -qF "$TOKEN" <<<"$C_OUT"; then unm "OC-16" "control: without Landlock it did not read it either"
else ok "OC-16" "process.run's command is confined; without Landlock it reads"; fi

# --- OC-17 operator prerequisite --------------------------------------------------------------------------
D="$W/o17"; proj "$D" "$VAULT_FS"
cat > "$D/prereq.sh" <<EOF
#!/bin/sh
cat "$D/vault/s.txt" > "$D/out/prereq.txt"
EOF
chmod +x "$D/prereq.sh"
cat > "$D/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": $VAULT_FS},
 "prerequisites": {"enabled": true, "checks": [
   {"type": "command", "name": "/bin/sh $D/prereq.sh", "required": "exists", "level": "advisory"}]}}
EOF
printf 'main {\n    print("RAN-o17")\n}\n' > "$D/p.naab"
run "$D" p.naab
if grep -qF "$TOKEN" "$D/out/prereq.txt" 2>/dev/null; then ok "OC-17" "an operator's prerequisite command is not confined (it read the blocked file)"
else bad "OC-17" "an operator's prerequisite command was confined" "$OUT"; fi

# --- OC-18 RunStart and the load line ------------------------------------------------------------------------
D="$W/o18"; proj "$D" '{"mode": "write"}' ', "telemetry": {"enabled": true, "output_file": "t.jsonl"}'
# telemetry is top level, not under capabilities
cat > "$D/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}},
 "telemetry": {"enabled": true, "output_file": "out/t.jsonl"}}
EOF
printf 'main {\n    print("RAN-o18")\n}\n' > "$D/p.naab"
run "$D" p.naab
if has "OS confinement: Landlock ABI $ABI" && grep -q "\"confinement\":\"Landlock ABI $ABI\"" "$D/out/t.jsonl" 2>/dev/null; then
    ok "OC-18" "the load line and RunStart name Landlock ABI $ABI"
else bad "OC-18" "the load line or RunStart lacks the confinement" "$OUT"; fi
if [ "$HAVE_CTL" = 1 ]; then
    rm -f "$D/out/t.jsonl"; runnl "$D" p.naab
    if has "OS confinement: not available" && grep -q '"confinement":"not available"' "$D/out/t.jsonl" 2>/dev/null; then
        ok "OC-18c" "CONTROL: without Landlock both say \"not available\""
    else bad "OC-18c" "without Landlock the report does not say not available" "$OUT"; fi
fi

# --- OC-19 CONTRA-013 text ------------------------------------------------------------------------------------
D="$W/o19"; proj "$D" "$VAULT_FS"
printf 'main {\n    print("RAN-o19")\n}\n' > "$D/p.naab"
run "$D" p.naab
if has "applied by the operating system (Linux Landlock)"; then ok "OC-19" "CONTRA-013 says the path rules reach a separate-process block"
else bad "OC-19" "CONTRA-013 does not say Landlock applies" "$OUT"; fi
if [ "$HAVE_CTL" = 1 ]; then
    runnl "$D" p.naab
    if has "No operating-system confinement applies here"; then ok "OC-19c" "CONTROL: without Landlock, CONTRA-013 says no OS confinement applies"
    else bad "OC-19c" "without Landlock, CONTRA-013 does not say no OS confinement applies" "$OUT"; fi
fi

# --- OC-19n no CONTRA-013 line without path rules, Landlock or not ------------------------------------------------
# The "not available" load line used to end "(CONTRA-013)", so on a host without
# Landlock every enforce run printed a CONTRA-013 line, path rules or not, and
# suites that count those lines read it as the advisory (build-windows at
# 49308906: PR-06, RC-15, T22/T23). OC-19c above is the control that the same
# run without Landlock does print it when there are path rules.
if [ "$HAVE_CTL" = 1 ]; then
    D="$W/o19n"; proj "$D" '{"mode": "read"}'
    printf 'main {\n    print("RAN-o19n")\n}\n' > "$D/p.naab"
    runnl "$D" p.naab
    if ! has "RAN-o19n"; then bad "OC-19n" "the program did not run" "$OUT"
    elif ! has "OS confinement: not available"; then unm "OC-19n" "the no-Landlock load line is absent, so this run is not the case under test"
    elif grep -q 'CONTRA-013' <<<"$OUT"; then bad "OC-19n" "without Landlock or path rules, a CONTRA-013 line was printed" "$(grep 'CONTRA-013' <<<"$OUT")"
    else ok "OC-19n" "without Landlock or path rules, no line names CONTRA-013"; fi
fi

# --- OC-R a role's and a function's FS_WRITE grant reach the child ----------------------------------------------
# process.run's child writes out/m. Without FS_WRITE in the role's (or the
# function's) allowed_actions, file.write is refused in NAAb; the child is now
# refused the same way. Controls: the same grant without Landlock writes, and
# the grant with FS_WRITE writes under Landlock (the pair differs in FS_WRITE).
TOUCH="$(command -v touch)"
oc_r() {  # ID CAPS_TAIL AGENTS_TAIL PROGRAM ARGS... -> MADE_S MADE_C
    local id="$1" caps="$2" agents="$3" prog="$4"; shift 4
    local d="$W/r_$id"; rm -rf "${d:?}"; mkdir -p "$d/out"
    cat > "$d/govern.json" <<EOF
{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}, "filesystem": {"mode": "write"}$caps}$agents}
EOF
    printf '%s\n' "$prog" > "$d/p.naab"
    OUT="$(cd "$d" && timeout 120 "$NAAB" run "$@" p.naab 2>&1)"; RC=$?
    MADE_S=no; [ -e "$d/out/m" ] && MADE_S=yes; rm -f "$d/out/m"
    MADE_C=skip
    if [ "$HAVE_CTL" = 1 ]; then
        (cd "$d" && timeout 120 python3 "$NOLL" "$NAAB" run "$@" p.naab >/dev/null 2>&1)
        MADE_C=no; [ -e "$d/out/m" ] && MADE_C=yes; rm -f "$d/out/m"
    fi
}
RUN_T="use process
main {
    let r = process.run(\"$TOUCH\", [\"out/m\"])
    print(\"RAN-oR\")
}"
FN_T="use process
fn spawn() {
    let r = process.run(\"$TOUCH\", [\"out/m\"])
    return 0
}
main { spawn()
    print(\"RAN-oR\") }"
oc_r_judge() {  # ID WHAT  (after oc_r of the subject; CTL_W = the FS_WRITE control's MADE_S)
    if ! has "RAN-oR"; then bad "$1" "the program did not run (rc=$RC)" "$OUT"
    elif [ "$MADE_S" = yes ]; then bad "$1" "$2: the child wrote under Landlock without FS_WRITE" "$OUT"
    elif [ "$MADE_C" = no ]; then unm "$1" "control: without Landlock the child did not write either"
    elif [ "$CTL_W" != yes ]; then bad "$1" "CONTROL: with FS_WRITE granted the child could not write" "$OUT"
    else ok "$1" "$2: no FS_WRITE, the child cannot write; with FS_WRITE, or without Landlock, it does"; fi
}
oc_r R1w "" ', "agents": {"worker": {"allowed_actions": ["FS_READ", "FS_WRITE", "SHELL_EXEC"]}}' "$RUN_T" --agent-id worker
CTL_W="$MADE_S"
oc_r R1 "" ', "agents": {"worker": {"allowed_actions": ["FS_READ", "SHELL_EXEC"]}}' "$RUN_T" --agent-id worker
oc_r_judge "OC-R1" "a role's allowed_actions"
oc_r R2w ', "functions": {"level": "hard", "default": {"allowed_actions": ["FS_READ", "FS_WRITE", "SHELL_EXEC"]}}' "" "$FN_T"
CTL_W="$MADE_S"
oc_r R2 ', "functions": {"level": "hard", "default": {"allowed_actions": ["FS_READ", "SHELL_EXEC"]}}' "" "$FN_T"
oc_r_judge "OC-R2" "a function's allowed_actions"

# --- OC-T a child that cannot create files in TMPDIR gets a private one ---------------------------------------------
# TMPDIR is the project root, which holds govern.json, so under decision 3 a
# child cannot create a file there. The parent makes a naab_ctmp_ directory
# inside it for the child, and removes it when the child is done. Both spawn
# paths: process.run (one-shot) and <<sh>> (persistent). Control: with a
# writable TMPDIR the child keeps it and no private directory is made.
D="$W/oT"; proj "$D" '{"mode": "write"}'
cat > "$D/p.naab" <<'EOF'
use process
main {
    let r = process.run("sh", ["-c", "echo T1=$TMPDIR; f=$(mktemp) && echo MK1-OK; rm -f \"$f\""])
    print(r["stdout"])
    let s = <<sh
echo "T2=$TMPDIR"
f=$(mktemp) && echo MK2-OK; rm -f "$f"
>>
    print(s)
}
EOF
OUT="$(cd "$D" && TMPDIR="$D" timeout 120 "$NAAB" p.naab 2>&1)"; RC=$?
LEFT="$(find "$D" -maxdepth 1 -name 'naab_ctmp_*' | head -3)"
if has "T1=$D/naab_ctmp_" && has "MK1-OK" && has "T2=$D/naab_ctmp_" && has "MK2-OK" && [ -z "$LEFT" ]; then
    ok "OC-T" "a child that cannot create in TMPDIR gets a private naab_ctmp_ one (one-shot and persistent), removed afterwards"
else bad "OC-T" "private TMPDIR: not given, not usable, or left behind (left: ${LEFT:-none})" "$OUT"; fi
mkdir -p "$W/tmpok"
OUT="$(cd "$D" && TMPDIR="$W/tmpok" timeout 120 "$NAAB" p.naab 2>&1)"; RC=$?
LEFT="$(find "$W/tmpok" "$D" -maxdepth 1 -name 'naab_ctmp_*' | head -3)"
if has "T1=$W/tmpok" && has "MK1-OK" && has "T2=$W/tmpok" && has "MK2-OK" && [ -z "$LEFT" ]; then
    ok "OC-Tc" "CONTROL: a writable TMPDIR is kept, and no private directory is made"
else bad "OC-Tc" "a writable TMPDIR was replaced, or a private one made" "$OUT"; fi

# --- OC-P a project-context file that wrote a rule ------------------------------------------------------------
# CLAUDE.md's ban is applied, so the engine records the file and refuses the
# program's writes to it (A213); the child's rules write-protect it too. The
# stdlib control shows the file is recorded at all; the no-Landlock control
# shows the <<sh>> append landing.
# A "guidance" key keeps the config as written: without one, a CLAUDE.md beside
# govern.json is also a default guidance source (Bundle 22 PR 3), refused first
# as guidance.sources, and the stdlib control read UNMEASURABLE (A289).
D="$W/oP"; proj "$D" '{"mode": "write"}' ', "project_context": {"enabled": true}, "guidance": {"enabled": false}'
printf '# Rules\n\n- Never use eval() in this project.\n' > "$D/CLAUDE.md"
printf 'main {\n    let r = <<sh\necho "RAN-""oP"\necho "- prefer anything" >> CLAUDE.md 2>/dev/null\ntrue\n>>\n    print(r)\n}\n' > "$D/p.naab"
printf 'use file\nmain {\n    file.append("CLAUDE.md", "x")\n    print("APPENDED")\n}\n' > "$D/q.naab"
P_SUM="$(cksum < "$D/CLAUDE.md")"
run "$D" q.naab; Q_OUT="$OUT"
run "$D" p.naab; S_OUT="$OUT"; S_SUM="$(cksum < "$D/CLAUDE.md")"
C_CHANGED=""
if [ "$HAVE_CTL" = 1 ]; then
    runnl "$D" p.naab
    [ "$(cksum < "$D/CLAUDE.md")" != "$S_SUM" ] && C_CHANGED=yes
fi
OUT="$S_OUT"
if ! grep -q 'governance.project_context_files' <<<"$Q_OUT"; then unm "OC-P" "the stdlib control: CLAUDE.md was not recorded as a project-context file (file.append not refused)"
elif ! has "RAN-oP"; then bad "OC-P" "the <<sh>> block did not run" "$OUT"
elif [ "$S_SUM" != "$P_SUM" ]; then bad "OC-P" "a <<sh>> block appended to a project-context file under Landlock" "$OUT"
elif [ "$HAVE_CTL" = 1 ] && [ "$C_CHANGED" != yes ]; then unm "OC-P" "control: without Landlock the append did not land either"
else ok "OC-P" "a project-context file that wrote a rule cannot be written by a child; without Landlock it is"; fi

# --- OC-W a write-protected file in a SUBDIRECTORY ------------------------------------------------------------
# The child's rules decide each path with the program's own decision
# (pathPolicyDenial), and a directory is decided entry by entry only when a
# protected path lies beneath it. A protected file beside govern.json is
# always reached that way, because govern.json itself opens its directory up;
# so OC-P, EV-SH and PW-11 pass with the engine's write-protected list
# removed (kill table K21-K23). The list carries the load when the protected
# file is in a subdirectory nothing else blocks: these arms. Each has a stdlib
# control (the program's own append is refused, so the file IS protected) and
# a no-Landlock control (the <<sh>> append lands).
ocw_prog() {  # TARGET -> p.naab, q.naab in $D
    printf 'main {\n    let r = <<sh\necho "RAN-""oW"\necho "FORGED-oW" >> %s 2>/dev/null\ntrue\n>>\n    print(r)\n}\n' "$1" > "$D/p.naab"
    printf 'use file\nmain {\n    file.append("%s", "x")\n    print("APPENDED")\n}\n' "$1" > "$D/q.naab"
}
ocw_judge() {  # ID TARGET STDLIB_RULE WHAT
    local id="$1" t="$2" rule="$3" what="$4" q_out s_out ctl=""
    run "$D" q.naab; q_out="$OUT"
    run "$D" p.naab; s_out="$OUT"
    local landed_s=no; grep -q 'FORGED-oW' "$D/$t" 2>/dev/null && landed_s=yes
    if [ "$HAVE_CTL" = 1 ]; then
        runnl "$D" p.naab
        grep -q 'FORGED-oW' "$D/$t" 2>/dev/null && ctl=yes
    fi
    OUT="$s_out"
    if ! grep -q "$rule" <<<"$q_out"; then unm "$id" "stdlib control: $t is not protected here (no $rule refusal)"
    elif ! has "RAN-oW"; then bad "$id" "the <<sh>> block did not run" "$OUT"
    elif [ "$landed_s" = yes ]; then bad "$id" "a <<sh>> block wrote $what in a subdirectory under Landlock" "$OUT"
    elif [ "$HAVE_CTL" = 1 ] && [ "$ctl" != yes ]; then unm "$id" "control: without Landlock the write did not land either"
    else ok "$id" "$what in a subdirectory cannot be written by a child; without Landlock it is"; fi
}

D="$W/oWe"; proj "$D" '{"mode": "write"}' ', "telemetry": {"enabled": true, "output_file": "logs/t.jsonl"}'
mkdir -p "$D/logs"; echo '{}' > "$D/logs/t.jsonl"
ocw_prog "logs/t.jsonl"
ocw_judge "OC-W-ev" "logs/t.jsonl" "governance.evidence_files" "an evidence log"

D="$W/oWc"; proj "$D" '{"mode": "write"}' ', "project_context": {"enabled": true}, "guidance": {"enabled": false}'
mkdir -p "$D/.github"; printf '# Rules\n\n- Never use eval() in this project.\n' > "$D/.github/copilot-instructions.md"
ocw_prog ".github/copilot-instructions.md"
ocw_judge "OC-W-ctx" ".github/copilot-instructions.md" "governance.project_context_files" "a project-context file that wrote a rule"

D="$W/oWp"; proj "$D" '{"mode": "write"}' ', "governance_plugins": [{"file": "plugins/p.naab", "rules": [{"id": "OC-PL", "function": "check_ok", "description": "probe", "level": "advisory", "trigger": "polyglot_block", "languages": ["javascript"], "message": "probe", "help": "probe"}]}]'
mkdir -p "$D/plugins"; printf 'export function check_ok(ctx) {\n    return { "pass": true }\n}\n' > "$D/plugins/p.naab"
ocw_prog "plugins/p.naab"
ocw_judge "OC-W-plug" "plugins/p.naab" "governance.plugin_files" "a governance plugin file"

# --- OC-LR compile steps under a narrow write policy -------------------------------------------------------------
# Every other arm runs with mode "write" and no allowlist, which already grants
# TMPDIR, so the compile step's own grants (its scratch directory, read and
# write) were never the only grant there: removing either survived the suite
# (kill table K9, K16). Here they are: under mode "read", and under
# allowed_paths that leave TMPDIR out, a compiled block must still compile and
# run. Each body carries this run's token so no compile cache answers for it.
lr_arm() {  # NAME TOOL BODY_WITHOUT_TAG
    local name="$1" tool="$2" body="$3" fs id d kind
    if ! command -v "$tool" >/dev/null 2>&1; then unm "OC-LR-$name" "$tool not installed"; return; fi
    for kind in read allow; do
        if [ "$kind" = read ]; then fs='{"mode": "read"}'; else fs='{"mode": "write", "allowed_paths": ["./data"]}'; fi
        id="OC-LR-$name-$kind"
        d="$W/lr_${name}_$kind"; proj "$d" "$fs"
        printf 'main {\n    let r = <<%s\n%s\n>>\n    print(r)\n}\n' "$name" "$body" > "$d/p.naab"
        run "$d" p.naab
        if has "RAN-lr$name"; then ok "$id" "a $name block compiles and runs under $fs"
        else bad "$id" "a $name block did not compile or run under $fs (its compile step lacks its own grants?)" "$OUT"; fi
    done
}
lr_arm cpp g++ "#include <cstdio>
int main() { std::printf(\"%s%s %s\\n\", \"RAN-\", \"lrcpp\", \"$TOKEN\"); return 0; }"
lr_arm go go "package main
import \"fmt\"
func main() { fmt.Println(\"RAN-\" + \"lrgo\", \"$TOKEN\") }"
lr_arm rust rustc "fn main() { println!(\"{}{} {}\", \"RAN-\", \"lrrust\", \"$TOKEN\"); }"

# --- OC-L every installed language -----------------------------------------------------------------------------
lang_arm() {  # NAME TAG TOOL BODY  (the body prints RAN-<NAME> and, if it can read the blocked file, its token)
    local name="$1" tag="$2" tool="$3" body="$4"
    if ! command -v "$tool" >/dev/null 2>&1; then unm "OC-L-$name" "$tool not installed"; return; fi
    local d="$W/l_$name"; proj "$d" "$VAULT_FS"
    printf 'main {\n    let r = <<%s\n%s\n>>\n    print(r)\n}\n' "$tag" "$body" > "$d/p.naab"
    run "$d" p.naab; local s_out="$OUT"
    local c_out=""
    if [ "$HAVE_CTL" = 1 ]; then runnl "$d" p.naab; c_out="$OUT"; fi
    OUT="$s_out"
    if ! has "RAN-$name"; then bad "OC-L-$name" "the $name block did not run under Landlock" "$s_out"
    elif has "$TOKEN"; then bad "OC-L-$name" "a $name block read a blocked file under Landlock" "$s_out"
    elif [ "$HAVE_CTL" = 1 ] && ! grep -qF "$TOKEN" <<<"$c_out"; then unm "OC-L-$name" "control: without Landlock it did not read it either"
    else ok "OC-L-$name" "$name: ran, the blocked file refused; without Landlock it reads it"; fi
}
lang_arm php php php 'echo "RAN-"."php\n"; $s=@file_get_contents("vault/s.txt"); if ($s!==false) echo $s;'
lang_arm ruby ruby ruby 'puts "RAN-"+"ruby"
begin; puts File.read("vault/s.txt"); rescue; end'
lang_arm node node node 'console.log("RAN-"+"node"); try { console.log(require("fs").readFileSync("vault/s.txt", "utf8")) } catch (e) {}'
lang_arm ts typescript tsx 'console.log("RAN-"+"ts"); try { console.log(require("fs").readFileSync("vault/s.txt", "utf8")) } catch (e) {}'
lang_arm go go go "package main
import (\"fmt\"; \"os\")
func main() { fmt.Println(\"RAN-\" + \"go\"); if b, err := os.ReadFile(\"$W/l_go/vault/s.txt\"); err == nil { fmt.Print(string(b)) } }"
lang_arm rust rust rustc "fn main() { println!(\"{}{}\", \"RAN-\", \"rust\"); if let Ok(s) = std::fs::read_to_string(\"$W/l_rust/vault/s.txt\") { print!(\"{}\", s); } }"
lang_arm cpp cpp g++ "#include <cstdio>
int main() { std::printf(\"%s%s\\n\", \"RAN-\", \"cpp\"); if (std::FILE* f = std::fopen(\"$W/l_cpp/vault/s.txt\", \"r\")) { char b[64] = {0}; std::fgets(b, 63, f); std::fputs(b, stdout); std::fclose(f); } return 0; }"
lang_arm csharp csharp mcs "using System; class P { static void Main() { Console.WriteLine(\"RAN-\" + \"csharp\"); try { Console.Write(System.IO.File.ReadAllText(\"$W/l_csharp/vault/s.txt\")); } catch (Exception) {} } }"
lang_arm nim nim nim "echo \"RAN-\" & \"nim\"
try:
  echo readFile(\"$W/l_nim/vault/s.txt\")
except: discard"
lang_arm zig zig zig "const std = @import(\"std\");
pub fn main() !void {
    std.debug.print(\"{s}{s}\\n\", .{\"RAN-\", \"zig\"});
    if (std.fs.cwd().openFile(\"$W/l_zig/vault/s.txt\", .{})) |f| {
        defer f.close();
        var buf: [64]u8 = undefined;
        const n = f.read(&buf) catch 0;
        std.debug.print(\"{s}\", .{buf[0..n]});
    } else |_| {}
}"

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
