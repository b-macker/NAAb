#!/usr/bin/env bash
# test_cli.sh -- the CLI's subcommands answer as documented.
#
# Rewritten 2026-12-13 (A234). The old suite defaulted to ~/naab-lang, which no
# container here has, ran top-level statements NAAb no longer parses, and
# checked headings the commands no longer print; it was registered nowhere, so
# its 7 failures reported nothing. It now runs the build's binary on programs
# with a main block, from a temporary directory (no govern.json there, so
# --no-governance waives the requirement), and checks what each command prints.
#
# Arms:
#   CL-01  version names naab-lang
#   CL-02  help prints a usage line
#   CL-03  run executes a program and prints its exact output (the positive
#          control: a dead interpreter fails here)
#   CL-04  parse reports the main block
#   CL-05  check passes a program with no type errors
#   CL-06  a program that throws exits non-zero with its message
#   CL-07  an unknown command exits non-zero
#   CL-08  a missing file exits non-zero
#   CL-09  validate with no argument prints its usage and exits non-zero
#   CL-10  stats prints its heading
#
# Usage: bash tests/integration/test_cli.sh [path/to/naab-lang]
set -uo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -6 | sed 's/^/       | /'; }

if [ ! -x "$NAAB" ]; then
    echo "  FAIL [SETUP] $NAAB is not built"
    exit 1
fi

T="$(mktemp -d "${TMPDIR:-/tmp}/naab-cli-XXXXXX")"
trap 'rm -rf "$T"' EXIT
printf 'main {\n    print("CLI-OK " + (6 * 7))\n}\n' > "$T/ok.naab"
printf 'main {\n    throw "Intentional error"\n}\n' > "$T/err.naab"

# cli ARGS... -> OUT, RC (run from the temporary directory)
cli() { OUT="$(cd "$T" && timeout 30 "$NAAB" "$@" 2>&1)"; RC=$?; OUT="${OUT//$'\r'/}"; }

cli --version
if [ "$RC" = 0 ] && grep -q '^naab-lang ' <<<"$OUT"; then ok "CL-01" "version names naab-lang"
else bad "CL-01" "version should print 'naab-lang <version>' (rc=$RC)" "$OUT"; fi

cli help
if grep -qi 'usage' <<<"$OUT"; then ok "CL-02" "help prints a usage line"
else bad "CL-02" "help should print a usage line (rc=$RC)" "$OUT"; fi

cli run ok.naab --no-governance
if [ "$RC" = 0 ] && grep -qx 'CLI-OK 42' <<<"$OUT"; then ok "CL-03" "run executes the program and prints its output"
else bad "CL-03" "run should print 'CLI-OK 42' and exit 0 (rc=$RC)" "$OUT"; fi

cli parse ok.naab
if [ "$RC" = 0 ] && grep -q 'Has main: yes' <<<"$OUT"; then ok "CL-04" "parse reports the main block"
else bad "CL-04" "parse should report 'Has main: yes' (rc=$RC)" "$OUT"; fi

cli check ok.naab
if [ "$RC" = 0 ] && grep -qi 'type check passed' <<<"$OUT"; then ok "CL-05" "check passes a program with no type errors"
else bad "CL-05" "check should pass ok.naab (rc=$RC)" "$OUT"; fi

cli run err.naab --no-governance
if [ "$RC" != 0 ] && grep -q 'Intentional error' <<<"$OUT"; then ok "CL-06" "a program that throws exits non-zero with its message"
else bad "CL-06" "a throwing program should exit non-zero and show its message (rc=$RC)" "$OUT"; fi

cli invalid_command
if [ "$RC" != 0 ]; then ok "CL-07" "an unknown command exits non-zero"
else bad "CL-07" "an unknown command should exit non-zero" "$OUT"; fi

cli run missing.naab --no-governance
if [ "$RC" != 0 ]; then ok "CL-08" "a missing file exits non-zero"
else bad "CL-08" "a missing file should exit non-zero" "$OUT"; fi

cli validate
if [ "$RC" != 0 ] && grep -q 'Usage: naab-lang validate' <<<"$OUT"; then ok "CL-09" "validate with no argument prints its usage and exits non-zero"
else bad "CL-09" "validate with no argument should print its usage (rc=$RC)" "$OUT"; fi

cli stats
if [ "$RC" = 0 ] && grep -q 'Block Usage Statistics' <<<"$OUT"; then ok "CL-10" "stats prints its heading"
else bad "CL-10" "stats should print its heading (rc=$RC)" "$OUT"; fi

echo ""
echo "  Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
