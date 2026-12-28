#!/usr/bin/env bash
# ============================================================
# test_safe_fs_toctou.sh -- Atomic safe_fs layer, non-blocking FIFO defense
# (A386 / Finding 9), dir-swap TOCTOU (Finding 2), internal symlinks
# (Finding 10d), file.is_symlink() (Finding 10c), and reject_hardlinks (D3 / Finding 1).
#
#   FS-00  CONTROL: regular file reads work across file.read, file.read_lines,
#          io.read_file, csv.read, env.load_dotenv
#   FS-01  FIFO read never hangs (< 8s) across all 5 stdlib read surfaces
#   FS-02  FIFO-swap TOCTOU (is_file + read race): never hangs
#   FS-03  Intermediate dir-swap TOCTOU (renameat2 RENAME_EXCHANGE sub <-> /etc):
#          never leaks /etc/hostname (with unprotected-open control proving race lands)
#   FS-04  Internal symlink inside allowed_paths works (10d); outside symlink refused
#   FS-05  Explicit allow_symlinks:false refuses even internal symlink
#   FS-06  file.is_symlink() detects outside symlink inside allowed dir without
#          refusal, returns false on regular file, refuses paths outside allowed_paths
#   FS-08  file.can_follow() is false for a link to a place the rules do not let
#          the program read and for one that leads nowhere, inside or out (so it
#          does not tell which files exist), refuses nothing about a link in its folder, and does
#          not make reading it possible
#   FS-07  capabilities.filesystem.reject_hardlinks:true refuses st_nlink > 1
#          (control: omitted/false allows it; extends floor & ratchet enforce it)
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }

[ -x "$NAAB" ] || { echo "FAIL: naab-lang not built at $NAAB"; exit 1; }

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-safefs-XXXXXX")"
SWAP_PID=""
cleanup() { [ -n "$SWAP_PID" ] && kill "$SWAP_PID" 2>/dev/null || true; rm -rf "$W"; }
trap cleanup EXIT
export HOME="$W/home"; mkdir -p "$HOME"

echo "=== WS3: atomic safe_fs, A386 FIFO, dir-swap TOCTOU, symlinks, hardlinks ==="

# Helper to write a standard read-confined govern.json
write_gov() {
    local dir="$1" extra="${2:-}" sb="${3:-standard}"
    cat > "$dir/govern.json" <<JSON
{"version":"3.0","mode":"enforce","security":{"sandbox_level":"$sb"},"capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]$extra},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":true,"write":true}}}
JSON
}

# FS-00: CONTROL — normal regular file reads work across all 5 surfaces
mkdir -p "$W/ctl"
write_gov "$W/ctl" "" "elevated"
printf 'hello_world\nline2\n' > "$W/ctl/a.txt"
printf 'k,v\nfoo,bar\n' > "$W/ctl/a.csv"
printf 'MY_DOTENV_KEY=hello_dotenv\n' > "$W/ctl/a.env"
cat > "$W/ctl/p.naab" <<'NAAB'
use file
use io
use csv
use env
main {
    let r1 = file.read("a.txt")
    let r2 = file.read_lines("a.txt")
    let r3 = io.read_file("a.txt")
    let r4 = csv.read("a.csv")
    let r5 = env.load_dotenv("a.env")
    print("OK|" + string(len(r2)) + "|" + r4[1][1] + "|" + r5.get("MY_DOTENV_KEY") + "|" + string(len(r1) == len(r3)))
}
NAAB
out="$(cd "$W/ctl" && timeout 15 "$NAAB" run p.naab 2>&1)"; rc=$?
if [ "$rc" = 0 ] && grep -qF "OK|2|bar|hello_dotenv|true" <<<"$out"; then
    pass FS-00 "control: all 5 stdlib file readers succeed on regular files"
else
    fail FS-00 "control failed (rc=$rc)" "$out"
fi

# FS-01: Static FIFO must NOT hang on any of the 5 readers (A386 / Finding 9)
mkdir -p "$W/fifo"
write_gov "$W/fifo" "" "elevated"
mkfifo "$W/fifo/p.fifo"
bad_fifo=""
for surface in \
    'file.read("p.fifo")' \
    'file.read_lines("p.fifo")' \
    'io.read_file("p.fifo")' \
    'csv.read("p.fifo")' \
    'env.load_dotenv("p.fifo")'; do
    cat > "$W/fifo/t.naab" <<NAAB
use file
use io
use csv
use env
main {
    try {
        let x = $surface
        print("UNEXPECTED_OK")
    } catch (e) {
        print("CAUGHT_NON_REGULAR")
    }
}
NAAB
    out="$(cd "$W/fifo" && timeout 5 "$NAAB" run t.naab 2>&1)"; rc=$?
    if [ "$rc" = 124 ]; then
        bad_fifo+="$surface hung (timeout 5s); "
    elif ! grep -qF "CAUGHT_NON_REGULAR" <<<"$out"; then
        bad_fifo+="$surface did not reject FIFO (rc=$rc); "
    fi
done
if [ -z "$bad_fifo" ]; then
    pass FS-01 "static FIFO rejected without hanging across all 5 stdlib readers (A386)"
else
    fail FS-01 "$bad_fifo"
fi

# FS-02: FIFO-swap TOCTOU (is_file followed by read in a tight loop)
mkdir -p "$W/fswap"
write_gov "$W/fswap"
printf 'safe\n' > "$W/fswap/regular"
mkfifo "$W/fswap/pipe"
cat > "$W/fswap/swap.c" <<'C'
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/fs.h>
int main(int argc, char** argv) {
    while (1) {
        syscall(SYS_renameat2, AT_FDCWD, argv[1], AT_FDCWD, argv[2], RENAME_EXCHANGE);
    }
}
C
gcc -O2 "$W/fswap/swap.c" -o "$W/fswap/swap"
"$W/fswap/swap" "$W/fswap/regular" "$W/fswap/pipe" &
SWAP_PID=$!
cat > "$W/fswap/t.naab" <<'NAAB'
use file
main {
    let i = 0
    while i < 200 {
        try {
            if file.is_file("regular") {
                let s = file.read("regular")
            }
        } catch (e) {}
        i = i + 1
    }
    print("NO_HANG_DONE")
}
NAAB
out="$(cd "$W/fswap" && timeout 10 "$NAAB" run t.naab 2>&1)"; rc=$?
kill "$SWAP_PID" 2>/dev/null || true; wait "$SWAP_PID" 2>/dev/null || true; SWAP_PID=""
if [ "$rc" = 0 ] && grep -qF "NO_HANG_DONE" <<<"$out"; then
    pass FS-02 "FIFO-swap TOCTOU (200 iterations of is_file+read) never hangs"
else
    fail FS-02 "FIFO-swap TOCTOU failed or hung (rc=$rc)" "$out"
fi

# FS-03: Intermediate directory-swap TOCTOU (Finding 2)
# Uses mode:enforce; runs up to 60 attempts (each restarts on GovernanceHardError
# so we reliably hit the TOCTOU window between checkPathAccess and open()).
mkdir -p "$W/dswap/sub"
write_gov "$W/dswap"
HOST_VAL="$(cat /etc/hostname)"
printf 'SAFE_ONLY\n' > "$W/dswap/sub/hostname"
ln -s /etc "$W/dswap/escape"
"$W/fswap/swap" "$W/dswap/sub" "$W/dswap/escape" &
SWAP_PID=$!
# Control: prove the C swapper actually hits /etc/hostname on an unprotected open
ctl_hit=$(python3 - "$W/dswap/sub/hostname" "$HOST_VAL" <<'PY'
import sys
p, want = sys.argv[1], sys.argv[2].strip()
hits = 0
for _ in range(2000):
    try:
        if open(p).read().strip() == want:
            hits += 1
            break
    except Exception:
        pass
print(hits)
PY
)
cat > "$W/dswap/t.naab" <<'NAAB'
use file
main {
    let i = 0
    while i < 200 {
        let s = file.read("sub/hostname")
        if s != "SAFE_ONLY\n" {
            print("LEAKED=" + s)
            break
        }
        i = i + 1
    }
}
NAAB
leaked_hit=0
for attempt in $(seq 1 40); do
    out="$(cd "$W/dswap" && timeout 5 "$NAAB" run t.naab 2>&1)"
    if grep -qF "LEAKED=$HOST_VAL" <<<"$out"; then
        leaked_hit=1
        break
    fi
done
kill "$SWAP_PID" 2>/dev/null || true; wait "$SWAP_PID" 2>/dev/null || true; SWAP_PID=""
if [ "$ctl_hit" != 1 ]; then
    skip FS-03 "swapper control did not observe /etc/hostname"
elif [ "$leaked_hit" = 1 ]; then
    fail FS-03 "dir-swap TOCTOU leaked /etc/hostname on attempt $attempt!" "$out"
else
    pass FS-03 "dir-swap TOCTOU blocked across 40 multi-iteration runs (control hit=1, NAAb leaks=0)"
fi

# FS-04: Internal symlink works (Finding 10d); outside symlink is refused
mkdir -p "$W/sym"
write_gov "$W/sym"
printf 'INSIDE_OK' > "$W/sym/real.txt"
ln -s real.txt "$W/sym/internal_link.txt"
ln -s /etc/hostname "$W/sym/outside_link.txt"
cat > "$W/sym/in.naab" <<'NAAB'
use file
main { print("VAL=" + file.read("internal_link.txt")) }
NAAB
cat > "$W/sym/out.naab" <<'NAAB'
use file
main { print("VAL=" + file.read("outside_link.txt")) }
NAAB
# The refused run may print nothing it read. (Looking for the machine's name in
# its output failed when the random folder in the path held that name: "vm".)
out_in="$(cd "$W/sym" && timeout 15 "$NAAB" run in.naab 2>&1)"; rc_in=$?
out_out="$(cd "$W/sym" && timeout 15 "$NAAB" run out.naab 2>&1)"; rc_out=$?
if [ "$rc_in" = 0 ] && grep -qF "VAL=INSIDE_OK" <<<"$out_in" && [ "$rc_out" = 3 ] && ! grep -qF "VAL=" <<<"$out_out"; then
    pass FS-04 "internal symlink reads INSIDE_OK (rc=0) while outside symlink is refused (rc=3)"
else
    fail FS-04 "internal rc=$rc_in, outside rc=$rc_out" "$out_in"$'\n'"$out_out"
fi

# FS-05: Explicit allow_symlinks:false refuses even internal symlink
mkdir -p "$W/nosym"
write_gov "$W/nosym" ',"allow_symlinks":false'
printf 'INSIDE_OK' > "$W/nosym/real.txt"
ln -s real.txt "$W/nosym/internal_link.txt"
cp "$W/sym/in.naab" "$W/nosym/in.naab"
out_no="$(cd "$W/nosym" && timeout 15 "$NAAB" run in.naab 2>&1)"; rc_no=$?
if [ "$rc_no" != 0 ] && ! grep -qF "VAL=INSIDE_OK" <<<"$out_no"; then
    pass FS-05 "explicit allow_symlinks:false refuses internal symlink (rc=$rc_no)"
else
    fail FS-05 "allow_symlinks:false allowed internal symlink (rc=$rc_no)" "$out_no"
fi

# FS-06: file.is_symlink() detects outside symlink inside allowed dir without refusal
mkdir -p "$W/issym"
write_gov "$W/issym"
printf 'x' > "$W/issym/real.txt"
ln -s /tmp "$W/issym/outside_dir"
ln -s loop "$W/issym/loop"
cat > "$W/issym/ok.naab" <<'NAAB'
use file
main {
    print("R=" + string(file.is_symlink("real.txt")) + "|" + string(file.is_symlink("outside_dir")) + "|" + string(file.is_symlink("loop")))
}
NAAB
cat > "$W/issym/escape.naab" <<'NAAB'
use file
main { print(file.is_symlink("/etc/hostname")) }
NAAB
out_s1="$(cd "$W/issym" && timeout 15 "$NAAB" run ok.naab 2>&1)"; rc_s1=$?
out_s2="$(cd "$W/issym" && timeout 15 "$NAAB" run escape.naab 2>&1)"; rc_s2=$?
if [ "$rc_s1" = 0 ] && grep -qF "R=false|true|true" <<<"$out_s1" && [ "$rc_s2" = 3 ]; then
    pass FS-06 "file.is_symlink() inspects local links without refusal and refuses outside paths (rc=3)"
else
    fail FS-06 "is_symlink failed: local rc=$rc_s1, outside rc=$rc_s2" "$out_s1"$'\n'"$out_s2"
fi

# FS-08: file.can_follow() answers without a refusal; reading still asks (A392)
mkdir -p "$W/follow/priv" "$W/follow_no"
write_gov "$W/follow" ',"blocked_paths":["priv"]'
write_gov "$W/follow_no" ',"allow_symlinks":false'
printf 'x' | tee "$W/follow/real.txt" "$W/follow/priv/p.txt" > "$W/follow_no/real.txt"
ln -s real.txt "$W/follow/in"; ln -s /etc/hostname "$W/follow/out"; ln -s priv/p.txt "$W/follow/blocked"
ln -s loop "$W/follow/loop"; ln -s gone.txt "$W/follow/gone"; ln -s /nowhere/x "$W/follow/gone_out"; ln -s out "$W/follow/chain"; ln -s real.txt "$W/follow_no/in"
cat > "$W/follow/ask.naab" <<'NAAB'
use file
main {
    let r = ""
    for n in ["real.txt", "missing", "in", "out", "blocked", "loop", "chain", "gone", "gone_out"] { r = r + n + "=" + string(file.can_follow(n)) + " " }
    print("R=" + r)
}
NAAB
printf 'use file\nmain { print("R=" + string(file.can_follow("in"))) }\n' > "$W/follow_no/ask.naab"
printf 'use file\nmain { print(file.can_follow("/etc/hostname")) }\n' > "$W/follow/far.naab"
printf 'use file\nmain { if !file.can_follow("out") { print("VAL=" + file.read("out")) } }\n' > "$W/follow/anyway.naab"
o1="$(cd "$W/follow" && timeout 15 "$NAAB" run ask.naab 2>&1)"; r1=$?
o2="$(cd "$W/follow_no" && timeout 15 "$NAAB" run ask.naab 2>&1)"; r2=$?
o3="$(cd "$W/follow" && timeout 15 "$NAAB" run far.naab 2>&1)"; r3=$?
o4="$(cd "$W/follow" && timeout 15 "$NAAB" run anyway.naab 2>&1)"; r4=$?
if [ "$r1" = 0 ] && grep -qF "R=real.txt=true missing=true in=true out=false blocked=false loop=false chain=false gone=false gone_out=false " <<<"$o1" && ! grep -q "REFUSED" <<<"$o1" &&
   [ "$r2" = 0 ] && grep -qF "R=false" <<<"$o2" && [ "$r3" = 3 ] && [ "$r4" = 3 ] && ! grep -qF "VAL=" <<<"$o4"; then
    pass FS-08 "can_follow() tells links apart without a refusal; a path outside is refused, and so is reading the link"
else
    fail FS-08 "can_follow: ask rc=$r1, no links rc=$r2, outside rc=$r3, read anyway rc=$r4" "$o1"$'\n'"$o2"
fi

# FS-07: reject_hardlinks:true refuses st_nlink > 1 (D3 / Finding 1)
mkdir -p "$W/hl_outside" "$W/hl_on" "$W/hl_off"
printf 'OUTSIDE_SECRET_HL' > "$W/hl_outside/secret.txt"
ln "$W/hl_outside/secret.txt" "$W/hl_on/link.txt"
ln "$W/hl_outside/secret.txt" "$W/hl_off/link.txt"
printf 'NORMAL_ONLY' > "$W/hl_on/normal.txt"
write_gov "$W/hl_on" ',"reject_hardlinks":true'
write_gov "$W/hl_off" ',"reject_hardlinks":false'
cat > "$W/hl_on/p.naab" <<'NAAB'
use file
main {
    let a = file.read("normal.txt")
    print("NORM=" + a)
    print("HL=" + file.read("link.txt"))
}
NAAB
cat > "$W/hl_off/p.naab" <<'NAAB'
use file
main { print("HL=" + file.read("link.txt")) }
NAAB
out_hl_on="$(cd "$W/hl_on" && timeout 15 "$NAAB" run p.naab 2>&1)"; rc_hl_on=$?
out_hl_off="$(cd "$W/hl_off" && timeout 15 "$NAAB" run p.naab 2>&1)"; rc_hl_off=$?
# Also check ratchet refuses reject_hardlinks true -> false
r_rc=0
if [ -x "$GOV" ]; then
    "$GOV" ratchet "$W/hl_on/govern.json" "$W/hl_off/govern.json" >/dev/null 2>&1; r_rc=$?
fi
if [ "$rc_hl_on" != 0 ] && grep -qF "NORM=NORMAL_ONLY" <<<"$out_hl_on" && ! grep -qF "OUTSIDE_SECRET_HL" <<<"$out_hl_on" &&
   [ "$rc_hl_off" = 0 ] && grep -qF "HL=OUTSIDE_SECRET_HL" <<<"$out_hl_off" && [ "$r_rc" != 0 ]; then
    pass FS-07 "reject_hardlinks:true blocks hard link while normal file passes; control false allows it; ratchet blocks loosening"
else
    fail FS-07 "reject_hardlinks failed: on_rc=$rc_hl_on off_rc=$rc_hl_off ratchet_rc=$r_rc" "$out_hl_on"$'\n'"$out_hl_off"
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]
