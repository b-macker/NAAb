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
# is judged is what those requests hold, not what the run prints. Its rules let it
# read its own folder and no other, so each arm asks it about that one, with the
# arm's files put there.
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
#   CQ-05  another folder than its own is refused, and nothing is sent
#   CQ-06  loading its rules prints no warning: each setting in them does
#          something (context_drift and an agent's timeout_seconds did not)
#   CQ-07  as an app it reads the folder it is started in and refuses another
#          one (Linux: naab-lang build makes apps there only)
#   CQ-08  a pipe named like a source file is passed over, and a file name or an
#          answer is shown without its terminal codes
#
# Kill table (each mutant of govern.json run, 2026-12-26): no_secrets removed
# CQ-01; mode write CQ-03; the old key variable every arm; the released file
# with the new variable CQ-01 CQ-03 (2026-12-27: and CQ-05 to CQ-07);
# allowed_paths removed CQ-05 CQ-07; timeout_seconds for timeout CQ-06; of the
# program: a pipe read, a name or an answer shown raw, each CQ-08. no_secrets at advisory survives by design:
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

# ask NAME FOLDER EDIT [ARGUMENT] -> OUT, RC, REQS, SENT: FOLDER's files, the
# example and its govern.json in one folder, as shipped, then EDIT (Python over the
# config g and the program p), pointed at a new stub. REQS counts the requests, SENT those that hold the key.
ask() {
    local d="$W/arm/$1"; mkdir -p "$d/app" "$d/stub"; cp "$2"/* "$d/app/"
    start_stub "${FIXTURE:-$W/fixture.json}" "$d/stub" || { OUT="the stub did not start"; RC=-1; REQS=-1; SENT=-1; return 1; }
    python3 - "$EX" "$d/app" "$STUB_PORT" "$3" <<'PY'
import json, sys
ex, app, port, edit = sys.argv[1:]
g = json.load(open(ex + "/govern.json", encoding="utf-8"))
p = open(ex + "/codebase_qa.naab", encoding="utf-8").read()
for a in g["agents"].values():
    a["api_base"] = "http://127.0.0.1:" + port
scope = {"g": g, "p": p, "app": app}; exec(edit, scope)
json.dump(scope["g"], open(app + "/govern.json", "w", encoding="utf-8"))
open(app + "/codebase_qa.naab", "w", encoding="utf-8").write(scope["p"])
PY
    OUT="$(cd "$d/app" && printf 'What does this do?\nexit\n' | timeout 60 "$NAAB" codebase_qa.naab ${4:+"$4"} 2>&1)"; RC=$?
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
ask write "$W/clean" "$WRITE"; a=$RC; refused=$([ -e "$W/arm/write/app/note.txt" ] && echo no || echo yes)
ask writable "$W/clean" "$WRITE; g['capabilities']['filesystem']['mode'] = 'write'"; b=$RC
if [ "$a" = 3 ] && [ "$refused" = yes ] && [ "$b" = 0 ] && [ -e "$W/arm/writable/app/note.txt" ]; then
    pass CQ-03 "a write is refused, and happens under a config that allows it"
else fail CQ-03 "the example may write" "as shipped: exit $a, refused $refused; allowed: exit $b"; fi

mkdir "$W/other"; printf 'x = 1\n' > "$W/other/main.py"
ask elsewhere "$W/clean" 'pass' "$W/other"
if [ "$RC" = 3 ] && [ "$REQS" = 0 ] && grep -q 'capabilities.filesystem.allowed_paths' <<<"$OUT"; then
    pass CQ-05 "another folder is refused, and nothing is sent"
else fail CQ-05 "it read another folder" "exit $RC, $REQS requests"$'\n'"$(tail -6 <<<"$OUT")"; fi

mkdir "$W/rules"; cp "$EX/govern.json" "$W/rules/"; printf 'main { print("LOADED") }\n' > "$W/rules/p.naab"
OUT="$(cd "$W/rules" && timeout 60 "$NAAB" p.naab 2>&1)"
warned="$(grep -i 'warning' <<<"$OUT")"
if grep -q LOADED <<<"$OUT" && [ -z "$warned" ]; then pass CQ-06 "its rules load without a warning"
else fail CQ-06 "a setting in its rules does nothing" "${warned:-$OUT}"; fi

printf '{"responses": [{"content": "It adds \\u001b]52;c;eA==\\u0007caf\\u00e9 numbers.", "input_tokens": 5, "output_tokens": 5}]}\n' > "$W/codes.json"
FIXTURE="$W/codes.json" ask odd "$W/clean" 'import os; os.mkfifo(app + "/pipe.py"); open(app + "/a\x1b[2Jb.py", "w").write("x = 1\n")'
if [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] && grep -qF 'a?[2Jb.py' <<<"$OUT" && grep -qF 'It adds ?]52;c;eA==?café numbers.' <<<"$OUT" &&
   ! grep -q $'\033' <<<"$OUT"; then
    pass CQ-08 "a pipe named like a source file is passed over, and neither a file name nor an answer can steer the terminal"
else fail CQ-08 "an odd folder" "exit $RC, $REQS requests"$'\n'"$(tail -8 <<<"$OUT" | cat -v)"; fi

if [ "$(uname -s)" = Linux ]; then
    mkdir -p "$W/app/src" "$W/app/stub"
    start_stub "$W/fixture.json" "$W/app/stub"
    python3 - "$EX/govern.json" "$W/app/src/govern.json" "$STUB_PORT" <<'PY'
import json, sys
g = json.load(open(sys.argv[1], encoding="utf-8"))
for a in g["agents"].values():
    a["api_base"] = "http://127.0.0.1:" + sys.argv[3]
json.dump(g, open(sys.argv[2], "w", encoding="utf-8"))
PY
    cp "$EX/codebase_qa.naab" "$W/app/src/"
    "$NAAB" build "$W/app/src/codebase_qa.naab" -o "$W/app/qa" > "$W/app/build.log" 2>&1
    own="$(cd "$W/clean" && printf 'What does this do?\nexit\n' | timeout 60 "$W/app/qa" 2>&1)"; a=$?
    sent=$(find "$W/app/stub" -name 'req_*' | wc -l)
    other="$(cd "$W/clean" && timeout 60 "$W/app/qa" "$W/other" 2>&1 < /dev/null)"; b=$?
    after=$(find "$W/app/stub" -name 'req_*' | wc -l)
    stop_stub
    if [ "$a" = 0 ] && grep -q 'It adds two numbers' <<<"$own" && [ "$b" = 3 ] && [ "$sent" -ge 2 ] && [ "$after" = "$sent" ]; then
        pass CQ-07 "as an app it answers about the folder it is started in, and refuses another"
    else fail CQ-07 "the app" "own folder: exit $a, $sent requests; another: exit $b, $after requests"$'\n'"$(tail -4 <<<"$own")$(tail -4 "$W/app/build.log")"; fi
else
    echo "  SKIP [CQ-07] naab-lang build makes apps on Linux only"
fi

unset GEMINI_API_KEY; export GK1=stub-key
ask nokey "$W/clean" 'pass'
if [ "$RC" != 0 ] && [ "$REQS" = 0 ] && grep -q 'GEMINI_API_KEY' <<<"$OUT"; then pass CQ-04 "without GEMINI_API_KEY nothing is sent, and the message names it"
else fail CQ-04 "the key variable" "exit $RC, $REQS requests"$'\n'"$(tail -6 <<<"$OUT")"; fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" = 0 ]
