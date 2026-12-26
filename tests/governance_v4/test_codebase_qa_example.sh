#!/usr/bin/env bash
# ============================================================
# test_codebase_qa_example.sh -- examples/codebase_qa keeps a key it finds in
# the user's folder away from the model (A370)
#
# THE FAILURE THIS CATCHES
#
# The example reads up to twenty files from a folder and sends them to a model.
# Its govern.json did not ask for the secret check on what the PROGRAM sends,
# which is off unless a config sets it, so a folder holding a key was sent to
# the provider, key and all, in both requests, under "Governance: PASS"
# (observed on b739d5ea with a stand-in model). It also allowed writes the
# program never makes.
#
# The example runs as shipped, from its own directory layout, with two changes:
# the model is agent_stub.py on this machine, which keeps every request. What
# is judged is what those requests hold, not what the run prints.
#
#   CQ-00  CONTROL: a folder with no key is sent, and the answer is printed
#   CQ-01  a folder with a key in it: the run is refused (3) and no request is
#          made, naming the check, not the key
#   CQ-02  CONTROL for CQ-01: with the check taken out of the config the same
#          folder's key is in the request, so the probe can see one
#   CQ-03  the config allows no write: a write added to the program is refused,
#          and the same write under a config that allows it happens
#   CQ-04  the key variable is GEMINI_API_KEY, the one the other examples use:
#          without it nothing is sent
#
# Kill table (each mutant of govern.json run, 2026-12-26): no_secrets removed
# CQ-01; mode write CQ-03; the old key variable every arm; the released file
# with the new variable CQ-01 CQ-03. no_secrets at advisory survives by design:
# the engine raises it to soft, which refuses too (F3).
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
EX="${CQ_EXAMPLE:-$REPO/examples/codebase_qa}"
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       -> /'; }
source "$SCRIPT_DIR/../helpers/stub_platform.sh"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store

echo "=== examples/codebase_qa does not send a key it finds (A370) ==="
skip_if_no_stub_support      # Windows: says so and ends the suite
if ! command -v python3 >/dev/null; then
    fail CQ-00 "python3 is needed for the stand-in model"
    echo "=== Results: $PASS passed, $FAIL failed ==="; exit 1
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-cq-XXXXXX")"
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
trap 'stop_stub; rm -rf "$W"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"
unset GK1; export GEMINI_API_KEY=stub-key
# Built from parts, so this file holds no key-shaped text itself.
KEY="sk-ant-""api03-$(printf 'a%.0s' $(seq 40))"

mkdir -p "$W/clean" "$W/keyed"
printf 'def add(a, b): return a + b\n' | tee "$W/clean/main.py" > "$W/keyed/main.py"
printf '{"key": "%s"}\n' "$KEY" > "$W/keyed/config.json"
printf '{"responses": [{"content": "It adds two numbers.", "input_tokens": 5, "output_tokens": 5}]}\n' > "$W/fixture.json"

# ask NAME FOLDER EDIT -> OUT, RC, REQS, SENT: the example beside its govern.json
# as shipped, then EDIT (Python over the config g and the program p), pointed at
# a new stub. REQS counts the requests, SENT those that hold the key.
ask() {
    local d="$W/$1"; mkdir -p "$d/app" "$d/stub"
    start_stub "$W/fixture.json" "$d/stub" || { OUT="the stub did not start"; RC=-1; REQS=-1; SENT=-1; return 1; }
    python3 - "$EX" "$d/app" "$STUB_PORT" "$3" <<'PY'
import json, sys
ex, app, port, edit = sys.argv[1:]
g = json.load(open(ex + "/govern.json", encoding="utf-8"))
p = open(ex + "/codebase_qa.naab", encoding="utf-8").read()
for a in g["agents"].values():
    a["api_base"] = "http://127.0.0.1:" + port
scope = {"g": g, "p": p}; exec(edit, scope)
json.dump(scope["g"], open(app + "/govern.json", "w", encoding="utf-8"))
open(app + "/codebase_qa.naab", "w", encoding="utf-8").write(scope["p"])
PY
    OUT="$(cd "$2" && printf 'What does this do?\nexit\n' | timeout 60 "$NAAB" "$d/app/codebase_qa.naab" . 2>&1)"; RC=$?
    stop_stub
    REQS=$(find "$d/stub" -name 'req_*' | wc -l); SENT=0
    [ "$REQS" = 0 ] || SENT=$(grep -lF "$KEY" "$d"/stub/req_* | wc -l)
}

ask clean "$W/clean" 'pass'
if [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] && grep -q 'It adds two numbers' <<<"$OUT"; then
    pass CQ-00 "control: a folder with no key is sent ($REQS requests) and the answer is printed"
else fail CQ-00 "the example does not work" "exit $RC, $REQS requests"$'\n'"$(tail -6 <<<"$OUT")"; fi

ask keyed "$W/keyed" 'pass'
if [ "$RC" = 3 ] && [ "$REQS" = 0 ] && grep -q 'no_secrets' <<<"$OUT" && ! grep -qF "$KEY" <<<"$OUT"; then
    pass CQ-01 "a folder with a key in it: refused before any request, and the key is not shown"
else fail CQ-01 "a key in the user's folder" "exit $RC, $REQS requests, $SENT with the key"$'\n'"$(tail -6 <<<"$OUT")"; fi

ask unchecked "$W/keyed" 'g.pop("code_quality", None)'
if [ "$RC" = 0 ] && [ "$SENT" -ge 1 ]; then pass CQ-02 "control: without the check the key is in $SENT of $REQS requests"
else fail CQ-02 "the probe cannot see a key that was sent" "exit $RC, $REQS requests, $SENT with the key"; fi

WRITE='p = p.replace("main {", "main {\n    file.write(\"note.txt\", \"x\")", 1)'
ask write "$W/clean" "$WRITE"; a=$RC; refused=$([ -e "$W/clean/note.txt" ] && echo no || echo yes)
ask writable "$W/clean" "$WRITE; g['capabilities']['filesystem']['mode'] = 'write'"; b=$RC
if [ "$a" = 3 ] && [ "$refused" = yes ] && [ "$b" = 0 ] && [ -e "$W/clean/note.txt" ]; then
    pass CQ-03 "a write is refused, and happens under a config that allows it"
else fail CQ-03 "the example may write" "as shipped: exit $a, refused $refused; allowed: exit $b"; fi

unset GEMINI_API_KEY; export GK1=stub-key
ask nokey "$W/clean" 'pass'
if [ "$RC" != 0 ] && [ "$REQS" = 0 ] && grep -q 'GEMINI_API_KEY' <<<"$OUT"; then pass CQ-04 "without GEMINI_API_KEY nothing is sent, and the message names it"
else fail CQ-04 "the key variable" "exit $RC, $REQS requests"$'\n'"$(tail -6 <<<"$OUT")"; fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" = 0 ]
