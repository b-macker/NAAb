#!/usr/bin/env bash
# python_mode.sh -- where does this build run a <<python>> block?
#
# A build with pybind11 embeds Python: the block runs inside naab-lang, under
# the audit hook, and shares its variables with the next block. Every other
# build -- the release archives, every Windows build -- runs it as a separate
# python3. Both give the block's value (A365), so a value no longer tells them
# apart: suites that read "no value" as "not embedded" ask the program instead.
#
#   python_embedded "$NAAB"   # 0 = inside naab-lang, 1 = a separate process
#
# Use it only for an arm whose subject IS embedded Python (its audit hook, its
# shared variables). An arm that just needs a value needs no probe. A program
# that does not answer reads as embedded, so the arms run and fail rather than
# being skipped. tests/vm/test_python_block_value.sh PV-30 checks the answer
# against what two blocks actually share.

python_embedded() {
    case "$("$1" version 2>/dev/null)" in
        *"Python blocks: a separate python3 process"*) return 1 ;;
        *) return 0 ;;
    esac
}
