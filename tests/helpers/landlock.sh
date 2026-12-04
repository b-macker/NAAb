# Helpers for suites whose verdict depends on whether naab-lang confines the
# program's child processes with Linux Landlock (Bundle 24 PR 3,
# docs/plan-os-confinement.md). Source it; it defines functions only.
#
# A limit such suites used to pin ("a <<sh>> write still lands", CONTRA-013)
# now holds only where Landlock is missing, so each such arm is measured on
# both sides: as is (Landlock refuses it) and under tools/oscage/no_landlock.py
# (a seccomp filter answering ENOSYS to the Landlock system calls, so
# os_confinement "auto" runs the child unconfined -- the limit as before).
# The second run is also the first one's matched control: a refusal that
# happens without Landlock too is not Landlock's.

LL_NOLL="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/tools/oscage/no_landlock.py"

# ll_abi NAAB -> prints the Landlock ABI naab-lang reports, or nothing
ll_abi() {
    "$1" version 2>&1 | sed -n 's/^OS confinement: Landlock ABI \([0-9][0-9]*\)$/\1/p'
}

# ll_control_usable NAAB -> 0 when no_landlock.py removes Landlock for naab-lang
ll_control_usable() {
    local v
    v="$(python3 "$LL_NOLL" "$1" version 2>&1)"
    grep -q '^OS confinement: not available' <<<"$v"
}
