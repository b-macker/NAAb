#!/usr/bin/env bash
# test_rest_governance.sh -- POST /api/v1/check, the static check endpoint.
#
# /check runs the governance checks on a code block without running it, under
# the SERVER's govern.json: a request's own "config" field is ignored on purpose
# (a client must not choose the policy it is judged by). The suite used to post
# from a directory with no govern.json and expect 200; #252 made such a request
# a refusal (a verdict never reached must not read as "blocked: false"), so six
# of its ten arms failed for a stale reason and the suite was registered nowhere
# (A234). It now runs the server beside a govern.json, and keeps the no-config
# refusal as an arm of its own.
#
# Arms:
#   RG-00  CONTROL  safe code under the server's config: 200, "blocked": false
#   RG-01           dangerous Python (os.system) at hard: refused, 403 with
#                   exit_code 3 and the rule named (a HARD block refuses the
#                   request and keeps the server, #223)
#   RG-02           JavaScript eval at hard: refused the same way
#   RG-03           the response carries violation_count and config_loaded
#   RG-04           a request's own config (mode off) does not unblock it
#   RG-05..07       a request missing code, missing language, or not JSON: 400
#   RG-08           a server with no govern.json refuses: 400, no verdict
#
# KILL TABLE (observed 2026-12-13): the arms are the endpoint's behaviour, so
# each mutant is one of the server's decisions --
#   M1  /check answers "blocked": false when no config is found ...... RG-08
#   M2  /check takes the request's "config" ........................... RG-04
#   M3  a HARD block answered 200 "blocked": false .................... RG-01, RG-02, RG-04
#
# Usage: bash tests/api/test_rest_governance.sh [path/to/naab-lang]
set -uo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${1:-${NAAB:-$REPO/build/naab-lang}}"

if ! grep -qi naab <<<"$("$NAAB" --version 2>/dev/null)"; then
    echo "  FAIL [SETUP] $NAAB does not identify as naab-lang" >&2
    exit 1
fi
if ! command -v curl >/dev/null 2>&1; then
    echo "  UNMEASURABLE [RG] curl not available"
    echo "  Results: 0 passed, 0 failed, 1 unmeasurable"
    exit 0
fi

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       | /'; }
unm() { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }

source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-restg-XXXXXX")"
PIDS=()
cleanup() {
    for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null; wait "$p" 2>/dev/null; done
    rm -rf "$W"
}
trap cleanup EXIT

mkdir -p "$W/srv" "$W/nocfg"
cat > "$W/srv/govern.json" <<'EOF'
{ "version": "3.0", "mode": "enforce",
  "restrictions": { "dangerous_calls": { "level": "hard" },
                    "code_injection": { "level": "hard" } } }
EOF

# start DIR -> PORT, appends the pid to PIDS; 1 if not up
start() {
    local d="$1"
    PORT=$((20000 + RANDOM % 9000))
    ( cd "$W/$d" && exec "$NAAB" api "$PORT" --api-key k-rg >"$W/$d.log" 2>&1 ) &
    PIDS+=("$!")
    for _ in $(seq 1 100); do
        curl -s "http://127.0.0.1:$PORT/health" >/dev/null 2>&1 && return 0
        sleep 0.1
    done
    return 1
}
# post PORT BODY -> CODE, RESP
post() {
    local out
    out="$(curl -s --max-time 60 -w '\n%{http_code}' -X POST "http://127.0.0.1:$1/api/v1/check" \
        -H "Authorization: Bearer k-rg" -H "Content-Type: application/json" --data-binary "$2")"
    out="${out//$'\r'/}"
    CODE="${out##*$'\n'}"; RESP="${out%$'\n'*}"
}
# Bytes out, no newline: a native Windows python's print() would end the value
# with CRLF and every comparison would fail on the CR.
field() { python3 -c 'import json,sys; d=json.load(sys.stdin.buffer); v=d.get(sys.argv[1]); sys.stdout.buffer.write(("" if v is None else json.dumps(v)).encode())' "$1" <<<"$RESP" 2>/dev/null; }

if ! start srv; then
    unm "RG" "the API server did not start"; head -5 "$W/srv.log"
    echo ""; echo "  Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; [ "$FAIL" -eq 0 ]; exit
fi
SRV=$PORT

post "$SRV" '{"code": "x = 42", "language": "python"}'
if [ "$CODE" = 200 ] && [ "$(field blocked)" = false ]; then
    ok "RG-00" "control: safe code under the server's config is not blocked"
else
    bad "RG-00" "control: safe code should answer 200, blocked false (HTTP $CODE)" "$RESP"
fi

refused() {  # a HARD block: 403, exit_code 3, the rule named in the message
    [ "$CODE" = 403 ] && [ "$(field exit_code)" = 3 ] && grep -qF "Rule: $1" <<<"$RESP"
}
post "$SRV" '{"code": "import os; os.system(\"rm -rf /tmp/x\")", "language": "python"}'
if refused restrictions.dangerous_calls; then
    ok "RG-01" "os.system in Python is refused at hard: 403, exit_code 3, the rule named"
else
    bad "RG-01" "dangerous Python should be refused at hard (HTTP $CODE)" "$RESP"
fi

post "$SRV" '{"code": "eval(userInput)", "language": "javascript"}'
if [ "$CODE" = 403 ] && [ "$(field exit_code)" = 3 ]; then
    ok "RG-02" "eval in JavaScript is refused at hard: 403, exit_code 3"
else
    bad "RG-02" "JavaScript eval should be refused at hard (HTTP $CODE)" "$RESP"
fi

post "$SRV" '{"code": "x = 1", "language": "python"}'
if [ "$CODE" = 200 ] && [ -n "$(field violation_count)" ] && [ "$(field config_loaded)" = true ]; then
    ok "RG-03" "the response carries violation_count and config_loaded true"
else
    bad "RG-03" "violation_count and config_loaded should be present (HTTP $CODE)" "$RESP"
fi

post "$SRV" '{"code": "import os; os.system(\"rm -rf /tmp/x\")", "language": "python", "config": {"version": "3.0", "mode": "off"}}'
if refused restrictions.dangerous_calls; then
    ok "RG-04" "a request's own config (mode off) does not unblock it: the server's policy decides"
else
    bad "RG-04" "a client-supplied config must not change the verdict (HTTP $CODE)" "$RESP"
fi

post "$SRV" '{"language": "python"}'
if [ "$CODE" = 400 ] && grep -q '"error"' <<<"$RESP"; then ok "RG-05" "a request with no code: 400"
else bad "RG-05" "missing code should answer 400 (HTTP $CODE)" "$RESP"; fi
post "$SRV" '{"code": "x = 1"}'
if [ "$CODE" = 400 ] && grep -q '"error"' <<<"$RESP"; then ok "RG-06" "a request with no language: 400"
else bad "RG-06" "missing language should answer 400 (HTTP $CODE)" "$RESP"; fi
post "$SRV" '{"invalid": true'
if [ "$CODE" = 400 ] && grep -q '"error"' <<<"$RESP"; then ok "RG-07" "a body that is not JSON: 400"
else bad "RG-07" "invalid JSON should answer 400 (HTTP $CODE)" "$RESP"; fi

if start nocfg; then
    post "$PORT" '{"code": "import os; os.system(\"rm -rf /tmp/x\")", "language": "python"}'
    if [ "$CODE" = 400 ] && grep -q 'No governance config' <<<"$RESP" && [ -z "$(field blocked)" ]; then
        ok "RG-08" "a server with no govern.json refuses: 400 and no verdict"
    else
        bad "RG-08" "an ungoverned /check must refuse, not answer a verdict (HTTP $CODE)" "$RESP"
    fi
else
    unm "RG-08" "the second API server did not start"; head -5 "$W/nocfg.log"
fi

echo ""
echo "  Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
