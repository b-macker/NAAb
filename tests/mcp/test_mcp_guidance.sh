#!/usr/bin/env bash
# test_mcp_guidance.sh -- `naab-lang mcp`'s naab_guidance tool (Bundle 22 PR 2)
#
# The arms (MG-00..MG-08) are in mcp_guidance_arms.py. Red first: on master
# e63bc607 there is no naab_guidance tool, so MG-00 is UNMEASURABLE and the
# suite fails on it.
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-12-09 on the default build):
#   M-G1  the worker records with channel "script" (no channel parameter)  -> MG-02, MG-04 red
#   M-G2  the worker skips writeTelemetry() (no RunEnd)                    -> MG-02 red
#   M-G3  the off switch ignored in toolGuidance (listing kept)            -> MG-03 red
#   M-G4  the off switch ignored in toolList                               -> MG-03 red
#   M-G5  the worker ignores the request's topic (a fixed one)             -> MG-01, MG-01c, MG-07 red
#   M-G6  max_entries not passed to the worker                             -> MG-07 red
#   M-G7  the topic validation removed in the server                       -> MG-08 red
#   M-G8  the worker writes the history carry (no keepRunHistoryReadOnly()) -> MG-09 red
# MG-09 is from this PR's adversarial pass: the first build of the tool wrote
# a carry per call, aging every remembered refusal (observed: two calls moved
# its unseen count from 0 to 2; 50 erase it).
# Not mutated: the server's own output scan of the returned text. It runs the
# same patterns, under the same keys, as the worker's pull scan (secretFinding
# / piiFinding share their tables and their gating with checkSecrets /
# checkPii), so no input reaches it that the worker passed; MG-04 measures the
# scan that decides, and MG-04c that it is gated on no_secrets, as every
# guidance channel is.
#
# POSIX only, like the server's worker spawning: elsewhere UNMEASURABLE.

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

if [ "$(uname -s)" != "Linux" ]; then
    echo "  UNMEASURABLE [MG-*] the MCP server's workers are POSIX in this slice"
    exit 0
fi
if [ ! -x "$NAAB" ]; then
    echo "  FAIL [MG-pre] naab-lang not built at $NAAB"
    exit 1
fi

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_mcpg_XXXXXX")
trap 'rm -rf "$W"' EXIT

echo "=== MCP naab_guidance (Bundle 22 PR 2) ==="
OUT=$(timeout 300 python3 "$SCRIPT_DIR/mcp_guidance_arms.py" "$NAAB" "$W/arms" 2>&1)
RC=$?
sed 's/^/  /' <<<"$OUT"
if ! grep -q '^MG: ' <<<"$OUT"; then
    echo "  FAIL [MG-run] the arms did not finish (rc=$RC)"
    exit 1
fi
if grep -q '^SKIP \[' <<<"$OUT"; then
    exit 1
fi
[ "$RC" -eq 0 ]
