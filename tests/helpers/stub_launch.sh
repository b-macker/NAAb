#!/usr/bin/env bash
# ============================================================
# stub_launch.sh — one hardened launcher for agent_stub.py
#
# WHY THIS IS SHARED
#
# The naive launcher picks a random port with no bind check and waits a flat
# 5s for READY. Both fail on a loaded CI runner: a collision (or a lingering
# TIME_WAIT socket) leaves the stub dead, and python3 startup + bind can exceed
# 5s. Either way every assertion in the suite then fails, or the suite aborts,
# for a reason that has nothing to do with what it measures.
#
# That diagnosis was made once and the fix reached 2 of 29 suites. The rest
# kept the one-shot pick — invisibly, because CI was not running most of them.
# When the governance_v4 sweep started running all of them, the very first CI
# run went red on test_per_agent_signals.sh with "stub failed to start". The
# defect was years old; only its visibility was new.
#
# So the launcher lives here, once. A fix to it now reaches every caller,
# which is the whole point.
#
# THE SYSTEM PICKS THE PORT
#
# Until 2026-12-25 this guessed one in 20000-39999, three times. Linux gives
# outgoing connections ports from 32768 up, and a closed one stays taken for a
# minute, so a suite that makes thousands of agent calls fills part of the range
# the next guess comes from. All three guesses can then be taken: once in 4,968
# starts under load here ("Address already in use", three times). Port 0 asks
# the system for a free port; agent_stub.py prints the one it got.
#
# WINDOWS
#
# The retry path is actively harmful under MSYS2 and this is the FAILURE path
# specifically — a stub that comes up promptly never enters it, which is why
# Windows passed until the retry itself was added:
#   * `wait` after a plain TERM can block forever. run-all-tests.sh already
#     warns that native Windows binaries under MSYS2 ignore TERM; a process
#     tree holding an unkillable child is also why the runner could not
#     enforce its own step timeout.
#   * fork/exec costs ~50-100ms there, so a loop spawning grep + kill + sleep
#     per iteration is dominated by spawning rather than by intended waiting.
# Windows therefore keeps the single 5s attempt that ran green for many jobs.
# Most callers also source stub_platform.sh and skip Windows outright, but the
# guard is kept here so this is safe for the ones that do not.
#
# USAGE
#   source "<repo>/tests/helpers/stub_launch.sh"
#   start_stub "$WDIR/fixture.json" "$WDIR" || { skip "X-00" "stub failed"; exit 0; }
#   ...                                     # $STUB_PORT is set (0 if it failed)
#   stop_stub
#
# Source it by any path you like — it locates agent_stub.py relative to itself,
# so it does not care where the caller lives.
# ============================================================

STUB_PID="${STUB_PID:-}"
STUB_PORT="${STUB_PORT:-}"

# Resolve agent_stub.py from THIS file's location, not the caller's $SCRIPT_DIR.
# The original form was "$SCRIPT_DIR/../helpers/agent_stub.py", which silently
# assumes every caller lives in tests/<something>/ — true of the 30 suites this
# was extracted from, and false the moment examples/living-script_v3/run.sh
# sourced it, where it resolved to examples/helpers/ and the stub "failed to
# start" for a reason having nothing to do with ports.
#
# A helper that only works from one directory depth is a helper that will be
# copied rather than shared, which is the failure this file exists to end.
STUB_HELPER_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Sets STUB_PORT from the stub's "READY <port>" line; 1 until there is one.
_stub_ready() {  # $1=stub log
    local _port
    _port="$(sed -n 's/^READY \([0-9][0-9]*\).*/\1/p' "$1" 2>/dev/null)" || return 1
    [ -n "$_port" ] || return 1
    STUB_PORT="$_port"
}

start_stub() {  # $1=fixture json  $2=workdir
    local _fx="$1" _dir="$2" _try _i _tries=3
    case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) _tries=1 ;; esac
    # `if` rather than `&&`: the short-circuit form returns 1 when WINDIR is
    # unset, which is fatal to a `set -e` caller that invokes start_stub outside
    # a `||` guard. Same class of bug as the one fixed in stop_stub below.
    if [ -n "${WINDIR:-}" ]; then _tries=1; fi

    STUB_PORT=0
    for _try in $(seq 1 $_tries); do
        : > "$_dir/stub.log"
        python3 "$STUB_HELPER_DIR/agent_stub.py" 0 "$_fx" "$_dir" \
            > "$_dir/stub.log" 2>&1 &
        STUB_PID=$!

        if [ "$_tries" -eq 1 ]; then
            for _i in $(seq 1 50); do
                _stub_ready "$_dir/stub.log" && return 0
                sleep 0.1
            done
            return 1
        fi

        # 30s, not 5s — a slow start is not a failed start. sleep 0.5 keeps the
        # spawn count near the original despite the longer ceiling.
        for _i in $(seq 1 60); do
            _stub_ready "$_dir/stub.log" && return 0
            kill -0 "$STUB_PID" 2>/dev/null || break
            sleep 0.5
        done
        # SIGKILL, and no unbounded wait: reaping is not worth a hang.
        kill -9 "$STUB_PID" 2>/dev/null; STUB_PID=""
    done

    echo "  start_stub: no READY after $_tries attempt(s) — stub log tail:" >&2
    tail -3 "$_dir/stub.log" >&2 2>/dev/null
    return 1
}

# SAFE UNDER `set -e`, which the previous form was not.
#
# `wait` on a process that was just killed returns its signal status (143 for
# SIGTERM), and a bare `[ -n "$X" ] && cmd` returns 1 when X is empty. Under
# `set -euo pipefail` either one terminates the CALLER mid-suite, with no error
# text, immediately after a passing assertion -- which reads as the test dying
# for no reason rather than as a helper bug.
#
# This is not hypothetical and it is a large part of why this launcher had
# reached only 2 of 29 suites: repointing a `set -e` suite at it silently broke
# that suite, so whoever tried it reverted. test_output_admissibility.sh had
# already been bitten and carried `|| true` in its own local copy -- the only one
# of twelve identical-looking copies that did, and the difference was invisible
# until a batch repoint replaced the hardened copy with this one.
stop_stub() {
    if [ -n "${STUB_PID:-}" ]; then
        kill "$STUB_PID" 2>/dev/null || true
        wait "$STUB_PID" 2>/dev/null || true
    fi
    STUB_PID=""
}
