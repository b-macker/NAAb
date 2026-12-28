#!/usr/bin/env bash
# config_swap.sh -- an EXTERNAL operator that swaps govern.json under a running program
#
# Mid-run reload and ratchet tests need govern.json replaced while a NAAb
# program runs. They used to do it from inside the program, with a <<python>>
# block calling shutil.copy() onto govern.json. That only worked through a
# hole: govern.json, its .sig and the trusted keys are auto-protected
# (addGovernanceProtectedPaths), and the embedded Python audit hook did not
# consult the path policy. Now that it does, a Python write to govern.json is
# denied -- correctly -- and a <<shell>> cp is no substitute either, because
# several of these suites test LOOSENING shell, so their base config has it off.
#
# There used to be an IN-program route, examples/living-script's operator:
# process.run("mv", ...) then re-sign, through the governed SYS_EXEC path. It
# needed capabilities.shell, which these bases switch off, and under Linux
# Landlock (Bundle 24 PR 3) a child of the program cannot touch govern.json at
# all, so living-script's operator moved outside the program too (decision 15,
# examples/living-script/operator/config_operator.py). cd70a29b records the
# stale-.sig race every swap steps around: install the .sig first.
#
# What these tests model is an operator editing the config of a running
# program, so that is what this is: a background process outside the program.
# The program asks for a swap and waits for it to happen, so the timing stays
# deterministic:
#
#   bash:    start_swap_operator "$run_dir"      # before each naab run
#   python:  _swap("<src>", "<dst>")   # one round trip per call; by
#                                        # convention the .sig goes first
#
# The request travels through marker files in .swapq/, a subdirectory of the
# program's cwd (the run dir) that the operator makes. Not the run dir itself:
# under Linux Landlock a confined child (Bundle 24 PR 3, decision 3) and the
# confined embedded Python thread (PR 4, decision 19) cannot create a file in
# a directory that holds govern.json. The operator still answers a request in
# the run dir, for a caller written before PR 4 running where nothing confines
# it. Every <<python>> _swap in the suites writes .swapq/.swap_req,
# .swapq/.swap_req.ready and waits for .swapq/.swap_done.
#
# A <<shell>> block (or any separate-process language) asks through .swapq/
# the same way: The
# block defines the request function from $NAAB_SWAP_FN (exported below, so a
# quoted heredoc can use it) and calls it:
#
#   <<shell
#   eval "$NAAB_SWAP_FN"
#   naab_swap /abs/next/govern.json.sig govern.json.sig /abs/next/govern.json govern.json
#   >>
#
# Each SRC is absolute; each DST is relative to the block's cwd (the run dir).
# naab_swap returns non-zero if the operator did not answer within 60 s.
# naab_swap_text JSON SIG stages the text of a config and its signature in
# .swapq/ and installs both the same way (for a config the test presigned and
# handed to the program through the environment).

# Operators are tracked in FILES, not a shell variable: callers commonly start
# one inside $( ... ), a subshell whose variables die with it, and an operator
# that outlived its run kept serving the SAME directory. Two operators on one
# request race: a stale one finishing an earlier request deletes the next
# request's files and touches .swap_done, so the program is told a swap
# happened that never did (measured: .sig swapped, govern.json not, about 1
# run in 12 as a non-root user). One operator per directory, found in a registry
# keyed by the top-level shell's $$ -- unchanged in subshells -- so cleanup can
# reach every operator this test started. The registry names the directory too:
# it was a pidfile IN the directory, and a suite that deletes the directory
# before each arm (test_bounded_healing.sh) deleted that note and left the old
# operator running (BH-05 on GitHub, 2026-12-28; two operators answered "done"
# over the wrong files in 64 of 250 swaps, one in none of 250).
_swap_registry() { echo "${TMPDIR:-/tmp}/.naab-swap-ops.$$"; }

_swap_kill() {  # $1 = pid
    kill "$1" 2>/dev/null || true
    # `|| true`: callers may run under `set -e`.
    for _ in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$1" 2>/dev/null || return 0; sleep 0.05; done
    kill -9 "$1" 2>/dev/null || true
}

stop_swap_operators() {
    local reg p
    reg=$(_swap_registry)
    [ -f "$reg" ] || return 0
    while IFS=$'\t' read -r p _; do [ -n "$p" ] && _swap_kill "$p"; done < "$reg"
    rm -f "$reg"
}

start_swap_operator() {  # $1 = directory the program runs in
    local d="$1" old at
    if [ -f "$(_swap_registry)" ]; then
        while IFS=$'\t' read -r old at; do
            [ "$at" = "$d" ] && _swap_kill "$old"
        done < "$(_swap_registry)"
    fi
    rm -f "$d/.swap_req" "$d/.swap_req.ready" "$d/.swap_done"
    rm -rf "${d:?}/.swapq"; mkdir -p "$d/.swapq"
    (
        end=$((SECONDS + 180))
        while [ "$SECONDS" -lt "$end" ]; do
            for q in "$d" "$d/.swapq"; do
            if [ -f "$q/.swap_req.ready" ]; then
                # Precaution, not a measured fix. A reload that fires between
                # the two files sees new content under the old .sig and is
                # rejected; that rejection is NOT cached (cd70a29b: the mtime is
                # deliberately left uncached on signature failure so a later
                # valid .sig is retried), so the order is not load-bearing -- it
                # only avoids a spurious "Reload rejected" line. govern.json
                # lands last, by rename (atomic within a directory).
                # A native Windows python ends each line \r\n. Without this the
                # config was copied to a file named "govern.json\r", the program
                # was told the swap was done, and no reload arm there ever had one.
                while IFS=$'\t' read -r s t; do
                    t="${t%$'\r'}"
                    case "$t" in */govern.json|govern.json) ;; *) [ -n "$s" ] && cp "$s" "$t" ;; esac
                done < "$q/.swap_req"
                while IFS=$'\t' read -r s t; do
                    t="${t%$'\r'}"
                    case "$t" in */govern.json|govern.json) cp "$s" "$t.swaptmp" && mv -f "$t.swaptmp" "$t" ;; esac
                done < "$q/.swap_req"
                rm -f "$q/.swap_req" "$q/.swap_req.ready"
                touch "$q/.swap_done"
            fi
            done
            sleep 0.05
        done
    ) >/dev/null 2>&1 &
    printf '%s\t%s\n' "$!" "$d" >> "$(_swap_registry)"
}

# swap_unread OUTPUT -- 0 when this is Windows and the run shows no sign of
# having read a swapped config (neither accepted nor rejected). Such an arm has
# measured nothing there. Never 0 elsewhere: a swap that is not read on Linux or
# macOS is a failure.
swap_unread() {
    case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) return 1 ;; esac
    ! grep -qE 'Config reloaded mid-run|Reload rejected' <<<"$1"
}

# The shell side of the .swapq/ protocol (see the header). DST is made absolute
# here because the operator does not run in the program's directory.
NAAB_SWAP_FN='naab_swap() {
    rm -f .swapq/.swap_done .swapq/.swap_req.tmp
    while [ "$#" -ge 2 ]; do
        printf "%s\t%s\n" "$1" "$PWD/$2" >> .swapq/.swap_req.tmp
        shift 2
    done
    mv .swapq/.swap_req.tmp .swapq/.swap_req && : > .swapq/.swap_req.ready
    _i=0
    while [ ! -f .swapq/.swap_done ] && [ "$_i" -lt 1200 ]; do sleep 0.05; _i=$((_i + 1)); done
    [ -f .swapq/.swap_done ]
}
naab_swap_text() {
    printf "%s" "$1" > .swapq/next.json && printf "%s" "$2" > .swapq/next.sig &&
        naab_swap "$PWD/.swapq/next.sig" govern.json.sig "$PWD/.swapq/next.json" govern.json
}'
export NAAB_SWAP_FN
