#!/usr/bin/env bash
# ============================================================
# test_readme_operator_tools.sh -- every operator tool has a named user and a
# user-facing doc (Bundle 22 PR 4)
#
# docs/investigation-method.md, "Name the consumer before you build": a
# capability with no consumer is an open item, and one kept as a hand tool must
# have its user and its doc named. The README's table names, for each naab-gov
# command, who it is for and where it already runs; this suite keeps the table
# and the binary telling the same story, enumerated from the binary, not from a
# list typed here.
#
#   RT-00  CONTROL: naab-gov --help yields at least 15 commands (the probe reads
#          the help; an empty extraction would pass RT-01 for free)
#   RT-01  every command naab-gov --help lists has a row in the README's table
#   RT-01c CONTROL: a command planted in a copy of the help is reported missing
#   RT-02  every row names a command the help lists (no row for a gone command)
#   RT-03  the README's MCP client entry (a ```jsonc block: every ```json block is a
#          govern.json for test_readme_claims.sh RC-04) is JSON that starts
#          `naab-lang mcp`
#   RT-04  the README's REST section names every path the server serves
#          (enumerated from src/api/rest_api.cpp)
#
# Kill table (observed 2026-12-11): R-K1 a table row removed -> RT-01 and RT-01c red;
# R-K2 a row for a command the help lacks -> RT-02 red; R-K3 a REST path
# dropped from the README -> RT-04 red.
# Structural suite: it never runs naab-lang (dead-interpreter allowlist).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
README="$REPO/README.md"

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }

echo "=== every operator tool has a named user and doc ==="
if [ ! -x "$GOV" ]; then
    echo "  UNMEASURABLE: naab-gov not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi

# commands HELP_TEXT -> the command names, one per line, sorted, unique
commands() { grep -oE '^[[:space:]]+naab-gov [a-z][a-z-]*' <<<"$1" | awk '{print $2}' | sort -u; }
# rows -> the commands the README's table names
rows() { grep -oE '^\| `naab-gov [a-z][a-z-]*`' "$README" | sed 's/.*naab-gov //; s/`//' | sort -u; }

HELP=$("$GOV" --help 2>&1)
CMDS=$(commands "$HELP")
N=$(grep -c . <<<"$CMDS")
if [ "$N" -ge 15 ]; then
    pass RT-00 "CONTROL: naab-gov --help lists $N commands"
else
    fail RT-00 "the help yielded $N commands -- RT-01 would pass for free" "$(head -5 <<<"$HELP")"
fi

ROWS=$(rows)
missing=$(comm -23 <(printf '%s\n' "$CMDS") <(printf '%s\n' "$ROWS"))
if [ -z "$missing" ]; then
    pass RT-01 "every command naab-gov --help lists has a row naming its user"
else
    fail RT-01 "commands with no row in the README's table" "$(tr '\n' ' ' <<<"$missing")"
fi
planted=$(comm -23 <(commands "$HELP"$'\n''  naab-gov plantedcmd <x>   planted') <(printf '%s\n' "$ROWS"))
if [ "$planted" = "plantedcmd" ]; then
    pass RT-01c "CONTROL: a command planted in the help is reported missing"
else
    fail RT-01c "a planted command was not reported" "$planted"
fi
extra=$(comm -13 <(printf '%s\n' "$CMDS") <(printf '%s\n' "$ROWS"))
if [ -z "$extra" ]; then
    pass RT-02 "every row names a command the help lists"
else
    fail RT-02 "rows for commands naab-gov does not have" "$(tr '\n' ' ' <<<"$extra")"
fi

entry=$(python3 -I -c '
import json, re, sys
t = open(sys.argv[1], encoding="utf-8").read()
for block in re.findall(r"```jsonc\n(.*?)```", t, re.S):
    if "mcpServers" in block:
        d = json.loads(block)["mcpServers"]["naab"]
        print(d["command"], " ".join(d["args"]))
        break' "$README" 2>&1)
if grep -qE '^sh -c cd .+ && exec naab-lang mcp$' <<<"$entry"; then
    pass RT-03 "the README's MCP client entry starts naab-lang mcp in the project's directory"
else
    fail RT-03 "the MCP client entry is missing, not JSON, or does not start naab-lang mcp" "$entry"
fi

paths=$(grep -oE 'server\.(Get|Post)\("[^"]+"' "$REPO/src/api/rest_api.cpp" | sed 's/.*("//; s/"$//' | sort -u)
np=$(grep -c . <<<"$paths")
nodoc=""
for p in $paths; do grep -qF "\`GET $p\`" "$README" || grep -qF "\`POST $p\`" "$README" || nodoc="$nodoc $p"; done
if [ "$np" -ge 5 ] && [ -z "$nodoc" ]; then
    pass RT-04 "the README's REST section names all $np paths the server serves"
else
    fail RT-04 "REST paths the README does not name (or none found: $np)" "$nodoc"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
