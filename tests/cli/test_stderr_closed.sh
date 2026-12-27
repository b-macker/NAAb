#!/usr/bin/env bash
# ============================================================
# test_stderr_closed.sh -- closed, full, or broken stderr must never abort
# the process with SIGABRT (rc=134) (F-NEW-04).
#
# THE FAILURE THIS CATCHES
#
# fmt::print(stderr, ...) throws std::system_error on EBADF (closed fd 2),
# ENOSPC (/dev/full), or EPIPE (broken stderr pipe when SIGPIPE is ignored).
# In main.cpp, catch handlers call fmt::print(own_output, ...), where
# own_output is stderr in bundled-app mode, throwing a second uncaught
# std::system_error -> std::terminate() -> SIGABRT (exit 134).
#
#   SE-00  CONTROL: clean program and refused program exit 0 / 3 with open stderr
#   SE-01  naab-lang run with closed stderr (2>&-): clean exits 0, refusal exits 3
#   SE-02  naab-lang run with full stderr (2>/dev/full): clean exits 0, refusal exits 3
#   SE-03  bundled app with closed stderr (2>&-): clean exits 0, refusal exits 3
#   SE-04  bundled app with full stderr (2>/dev/full): clean exits 0, refusal exits 3
#   SE-05  bundled app with broken stderr pipe (SIGPIPE ignored): no SIGABRT (rc != 134)
#   SE-06  naab-lang --eval with closed stderr (2>&-): exits 1 (not 134)
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }

[ -x "$NAAB" ] || { echo "FAIL: naab-lang not built at $NAAB"; exit 1; }

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-stderr-XXXXXX")"
trap 'rm -rf "$W"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"

mkdir -p "$W/proj" "$W/refuse" "$W/run_dir"
cat > "$W/proj/govern.json" <<'JSON'
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}}}
JSON
cat > "$W/proj/ok.naab" <<'NAAB'
main { print("OK_OUT") }
NAAB
cp "$W/proj/govern.json" "$W/refuse/govern.json"
cat > "$W/refuse/bad.naab" <<'NAAB'
use file
main { print(file.read("/etc/hostname")) }
NAAB

echo "=== closed, full, and broken stderr never abort (SIGABRT / 134) ==="

# SE-00: control with open stderr
out_ok="$(cd "$W/proj" && timeout 30 "$NAAB" run ok.naab 2>"$W/e0")"; rc_ok=$?
out_bad="$(cd "$W/refuse" && timeout 30 "$NAAB" run bad.naab 2>"$W/e1")"; rc_bad=$?
if [ "$rc_ok" = 0 ] && [ "$out_ok" = "OK_OUT" ] && [ "$rc_bad" = 3 ]; then
    pass SE-00 "control: clean exits 0 with OK_OUT, governance refusal exits 3 with open stderr"
else
    fail SE-00 "control failed: ok=$rc_ok ($out_ok), bad=$rc_bad" "$(cat "$W/e0" "$W/e1")"
fi

# SE-01: naab-lang run with 2>&-
out_ok="$(cd "$W/proj" && timeout 30 "$NAAB" run ok.naab 2>&-)"; rc_ok=$?
out_bad="$(cd "$W/refuse" && timeout 30 "$NAAB" run bad.naab 2>&-)"; rc_bad=$?
if [ "$rc_ok" = 0 ] && [ "$out_ok" = "OK_OUT" ] && [ "$rc_bad" = 3 ]; then
    pass SE-01 "naab-lang run with closed stderr (2>&-): clean=$rc_ok, refusal=$rc_bad"
else
    fail SE-01 "naab-lang run 2>&- failed: ok=$rc_ok ($out_ok), bad=$rc_bad"
fi

# SE-02: naab-lang run with 2>/dev/full
if [ -w /dev/full ]; then
    out_ok="$(cd "$W/proj" && timeout 30 "$NAAB" run ok.naab 2>/dev/full)"; rc_ok=$?
    out_bad="$(cd "$W/refuse" && timeout 30 "$NAAB" run bad.naab 2>/dev/full)"; rc_bad=$?
    if [ "$rc_ok" = 0 ] && [ "$out_ok" = "OK_OUT" ] && [ "$rc_bad" = 3 ]; then
        pass SE-02 "naab-lang run with /dev/full stderr: clean=$rc_ok, refusal=$rc_bad"
    else
        fail SE-02 "naab-lang run 2>/dev/full failed: ok=$rc_ok ($out_ok), bad=$rc_bad"
    fi
else
    skip SE-02 "/dev/full not writable"
fi

# Build bundled apps on Linux for SE-03..SE-05
if [ "$(uname -s)" = Linux ]; then
    ( cd "$W/proj" && timeout 60 "$NAAB" build ok.naab -o "$W/app_ok" >/dev/null 2>&1 ); b1=$?
    ( cd "$W/refuse" && timeout 60 "$NAAB" build bad.naab -o "$W/app_bad" >/dev/null 2>&1 ); b2=$?
    if [ "$b1" != 0 ] || [ "$b2" != 0 ]; then
        fail SE-03 "failed to build test apps (b1=$b1 b2=$b2)"
        fail SE-04 "skipped due to build failure"
        fail SE-05 "skipped due to build failure"
    else
        # SE-03: bundled app with 2>&-
        out_ok="$(cd "$W/run_dir" && timeout 30 "$W/app_ok" 2>&-)"; rc_ok=$?
        out_bad="$(cd "$W/run_dir" && timeout 30 "$W/app_bad" 2>&-)"; rc_bad=$?
        if [ "$rc_ok" = 0 ] && [ "$out_ok" = "OK_OUT" ] && [ "$rc_bad" = 3 ]; then
            pass SE-03 "bundled app with closed stderr (2>&-): clean=$rc_ok, refusal=$rc_bad"
        else
            fail SE-03 "bundled app 2>&- failed: ok=$rc_ok ($out_ok), bad=$rc_bad"
        fi

        # SE-04: bundled app with 2>/dev/full
        if [ -w /dev/full ]; then
            out_ok="$(cd "$W/run_dir" && timeout 30 "$W/app_ok" 2>/dev/full)"; rc_ok=$?
            out_bad="$(cd "$W/run_dir" && timeout 30 "$W/app_bad" 2>/dev/full)"; rc_bad=$?
            if [ "$rc_ok" = 0 ] && [ "$out_ok" = "OK_OUT" ] && [ "$rc_bad" = 3 ]; then
                pass SE-04 "bundled app with /dev/full stderr: clean=$rc_ok, refusal=$rc_bad"
            else
                fail SE-04 "bundled app 2>/dev/full failed: ok=$rc_ok ($out_ok), bad=$rc_bad"
            fi
        else
            skip SE-04 "/dev/full not writable"
        fi

        # SE-05: bundled app with broken stderr pipe (SIGPIPE ignored, forcing EPIPE)
        rc_pipe=$(python3 - "$W/app_bad" "$W/run_dir" <<'PY'
import os, signal, subprocess, sys
app, cwd = sys.argv[1], sys.argv[2]
r, w = os.pipe()
os.close(r)  # broken pipe on write
def pre():
    signal.signal(signal.SIGPIPE, signal.SIG_IGN)
p = subprocess.run([app], cwd=cwd, stdout=subprocess.PIPE, stderr=w, preexec_fn=pre, timeout=30)
os.close(w)
print(p.returncode)
PY
)
        if [ "$rc_pipe" = 3 ]; then
            pass SE-05 "bundled app with EPIPE stderr exits cleanly (rc=3, not 134)"
        else
            fail SE-05 "bundled app with EPIPE stderr exited $rc_pipe (expected 3)"
        fi
    fi
else
    skip SE-03 "Linux only"
    skip SE-04 "Linux only"
    skip SE-05 "Linux only"
fi

# SE-06: CLI error path with closed stderr
"$NAAB" --eval 'print(1)' >/dev/null 2>&-; rc_eval=$?
if [ "$rc_eval" = 1 ]; then
    pass SE-06 "naab-lang --eval with closed stderr exits 1 (not 134)"
else
    fail SE-06 "naab-lang --eval 2>&- exited $rc_eval (expected 1)"
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]
