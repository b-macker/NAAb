#!/usr/bin/env bash
# test_mode_values.sh -- no config in the tree sets `mode` to a level name.
#
# A govern.json `mode` is enforce, audit or off. A level name there ("HARD",
# "advisory", ...) is not a mode: the loader reads it as enforce and warns
# (A83(d)). Eight test configs and a guide wrote one, and V-GOV-004's suite went
# unmeasured behind it (A295): its author meant one thing, the engine ran
# another, and nothing said so. This suite fails on any `"mode": "<level>"` in
# tests/, examples/, the guides and the template, so the next one is caught
# where it is written.
#
#   MV-00  CONTROL  the scanner finds a planted "mode": "HARD" and a planted
#                   "mode": "advisory" (it can see what it looks for)
#   MV-00c CONTROL  it does not flag "mode": "enforce", "audit", "off", or a
#                   level name under another key ("level": "hard")
#   MV-01           the tree has none
#
# The scan reads every key spelled exactly "mode", so a nested mode that takes
# a level name would be flagged too; none exists (filesystem.mode is
# read/write/none, subprocess_scrub_mode is its own key).
set -uo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"

PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       | /'; }

PAT='"mode"[[:space:]]*:[[:space:]]*"(hard|soft|advisory|detect|approval_required)"'
# scan ROOT... -> matching lines (file:line:text); records quote old configs,
# so the findings register is not scanned
scan() {
    grep -rniE "$PAT" "$@" 2>/dev/null | grep -v -e 'docs/open-investigations.md' -e 'test_mode_values.sh:' || true
}

T="$(mktemp -d "${TMPDIR:-/tmp}/naab-mv-XXXXXX")"
trap 'rm -rf "$T"' EXIT
printf '{ "mode": "HARD" }\n' > "$T/a.json"
printf 'cat > config.json <<EOF\n{"version":"5.0","mode":"advisory"}\nEOF\n' > "$T/b.sh"
printf '{ "mode": "enforce", "x": { "level": "hard" } }\n{"mode":"audit"}\n{"mode": "off"}\n' > "$T/c.json"

found="$(scan "$T/a.json" "$T/b.sh")"
if [ "$(printf '%s\n' "$found" | grep -c .)" = 2 ]; then
    ok "MV-00" "control: the scanner finds both planted level names"
else
    bad "MV-00" "control: the scanner should find 2 planted lines" "$found"
fi
found="$(scan "$T/c.json")"
if [ -z "$found" ]; then
    ok "MV-00c" "control: real modes and a level under another key are not flagged"
else
    bad "MV-00c" "control: the scanner flagged a valid config" "$found"
fi

cd "$REPO"
found="$(scan tests examples docs/*.md README.md govern-template.json)"
if [ -z "$found" ]; then
    ok "MV-01" "no config in tests/, examples/, the guides or the template sets mode to a level name"
else
    bad "MV-01" "a config sets mode to a level name (it loads as enforce; write enforce, audit or off)" "$found"
fi

echo ""
echo "  Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
