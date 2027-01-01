#!/usr/bin/env bash
# ============================================================
# test_failed_call_advice.sh -- what a failed model call and a program's own
# error tell whoever is at the keyboard (A393)
#
# THE FAILURE THIS CATCHES
#
# The first run of examples/codebase_qa with a real key, on a phone, 2026-12-28:
# 80 of 94 calls were answered "503, high demand", and the app told its user to
# check govern.json, which is inside the app. A wrong key was reported without
# the name of the variable that holds it; with a second try the reason was gone
# ("All API keys exhausted or dead"). Paths ended in "/", files came in a
# different order from run to run, and a program could not tell an empty line
# from the end of its input.
#
# The provider is agent_stub.py on this machine.
#
#   FC-00  CONTROL: a call that is answered
#   FC-01  each kind of failure gives its own advice, once, and keeps its reason
#   FC-02  a refused key keeps its reason when a second try finds no key left
#   FC-03  as an app: the same advice, and nothing about govern.json (Linux)
#   FC-04  an error the program throws: in a folder with its place, as an app in
#          the author's words (Linux and Windows)
#   FC-05  io.at_end() tells an empty line from the end of the input, both engines
#   FC-06  file.list_dir and io.list_dir give the names sorted, both engines
#   FC-07  a shortened path in a message has no slash after a file's name
#   FC-08  a key that is not set: in a folder both places it is looked for are named,
#          as an app the variable only, by create and by check (A411; Linux and Windows)
#   FC-09  a run that has used up its calls: an app names no setting of govern.json (Linux)
#   FC-10  a path with "home" in the middle is shortened whole, not cut in two (A408)
#
# Kill table (each fault planted, 2026-12-30): the old text of agent.create, or of
# agent.check, in an app FC-08; the hint about hard_stop in an app FC-09; the
# shortening of 2.0.5 FC-10 (tests/unit/path_shortening_test.cpp has its cases).
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
APP_FILE=""   # what `naab-lang build -o app` makes here; "" where it makes none
case "$(uname -s)" in Linux) APP_FILE=app ;; MINGW*|MSYS*|CYGWIN*) APP_FILE=app.exe ;; esac
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       -> /'; }
source "$SCRIPT_DIR/../helpers/stub_platform.sh"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-fc-XXXXXX")"
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
trap 'stop_stub; rm -rf "$W"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"

echo "=== what a failed call and an error say (A393) ==="

# ---- the end of the input, and the order of a folder: no model needed --------
mkdir -p "$W/plain/d"; cd "$W/plain" || exit 1
printf '{"version": "3.0", "mode": "audit", "security": {"sandbox_level": "elevated"}}\n' > govern.json
for n in delta alpha echo bravo charlie; do : > "d/$n.txt"; done
cat > end.naab <<'NAAB'
main {
    let n = 0
    while n < 9 {
        n = n + 1
        let line = io.read_line()
        print("[" + line + "]" + string(io.at_end()))
        if io.at_end() { break }
    }
}
NAAB
printf 'main { print(file.list_dir("d")) print(io.list_dir("d")) }\n' > order.naab
bad5=""; bad6=""
for engine in "" --tree-walk; do
    got="$(printf 'a\n\nb\n' | timeout 60 "$NAAB" $engine end.naab 2>/dev/null | tr -d '\r\n')"
    [ "$got" = "[a]false[]false[b]false[]true" ] || bad5="$bad5 ${engine:-vm}:$got"
    got="$(timeout 60 "$NAAB" $engine order.naab 2>/dev/null | tr -d ' "\r\n')"
    one="[alpha.txt,bravo.txt,charlie.txt,delta.txt,echo.txt]"
    [ "$got" = "$one$one" ] || bad6="$bad6 ${engine:-vm}:$got"
done
if [ -z "$bad5" ]; then pass FC-05 "io.at_end() is true only once a read found the end"; else fail FC-05 "the end of the input" "$bad5"; fi
if [ -z "$bad6" ]; then pass FC-06 "a folder's names come sorted from both functions"; else fail FC-06 "the order of a folder's names" "$bad6"; fi

mkdir -p "$W/short"; cd "$W/short" || exit 1
printf '{"version": "3.0", "mode": "enforce", "capabilities": {"filesystem": {"mode": "read", "allowed_paths": ["."]}}}\n' > govern.json
printf 'main { print(file.read("/usr/share/naab-no-such-folder/note.md")) }\n' > p.naab
got="$(timeout 60 "$NAAB" p.naab 2>&1 | tr -d '\r' | grep 'Resolved to:')"
if grep -qE 'naab-no-such-folder/note\.md$' <<<"$got"; then pass FC-07 "a shortened path ends with the file's name"
else fail FC-07 "a shortened path" "$got"; fi

H="$W/x/home/ann"; mkdir -p "$H/shop" "$H/diary"; cd "$H/shop" || exit 1
cp "$W/short/govern.json" .; printf 'main { print(file.read("../diary/may.txt")) }\n' > p.naab
got="$(timeout 60 "$NAAB" p.naab 2>&1 | tr -d '\r' | grep -oE '(Resolved to|Allowed \(resolved\)): .*')"
if [ "$got" = $'Resolved to: ann/diary/may.txt\nAllowed (resolved): home/ann/shop' ]; then pass FC-10 "a path with \"home\" in the middle is shortened whole"
else fail FC-10 "a path with \"home\" in the middle" "$got"; fi

# ---- a key that is not set -----------------------------------------------------
mkdir -p "$W/nokey"; cd "$W/nokey" || exit 1; unset FC_NONE
printf '{"version": "3.0", "mode": "enforce", "agents": {"helper": {"provider": "gemini", "model": "m", "api_key_env": "FC_NONE"}}}\n' > govern.json
printf 'use agent\nmain {\n    print("CHECK " + agent.check("helper")["error"])\n    agent.create("helper")\n}\n' > p.naab
folder="$(timeout 60 "$NAAB" p.naab 2>&1)"; a=$?
if [ "$a" != 1 ] || [ "$(grep -c 'naab/keys/' <<<"$folder")" != 2 ] || [ "$(grep -c 'FC_NONE' <<<"$folder")" -lt 3 ]; then
    fail FC-08 "a key that is not set, in a folder (exit $a)" "$folder"
elif [ -n "$APP_FILE" ]; then
    "$NAAB" build p.naab -o app > build.log 2>&1
    as_app="$(timeout 60 "./$APP_FILE" 2>&1)"; b=$?; as_app="${as_app//$'\r'/}"
    if [ "$b" = 1 ] && ! grep -q 'naab/keys' <<<"$as_app" && grep -qx "CHECK API key 'FC_NONE' not found in env" <<<"$as_app" &&
       grep -q 'Set the required API key environment variable: FC_NONE$' <<<"$as_app"; then
        pass FC-08 "a key that is not set: both places in a folder, the variable only as an app"
    else fail FC-08 "a key that is not set, as an app (exit $b)" "$as_app"$'\n'"$(tail -3 build.log)"; fi
else echo "  SKIP [FC-08] naab-lang build makes no apps on $(uname -s)"; fi

# ---- a program's own error ---------------------------------------------------
mkdir -p "$W/own"; cd "$W/own" || exit 1
printf '{"version": "3.0", "mode": "enforce"}\n' > govern.json
printf 'main {\n    throw "Nothing to do here."\n}\n' > p.naab
folder="$(timeout 60 "$NAAB" p.naab 2>&1)"; a=$?
if [ -n "$APP_FILE" ]; then
    "$NAAB" build p.naab -o app > build.log 2>&1
    as_app="$(timeout 60 "./$APP_FILE" 2>&1)"; b=$?; as_app="${as_app//$'\r'/}"
    if [ "$a" = 1 ] && [ "$b" = 1 ] && grep -q 'Uncaught exception: Nothing to do here' <<<"$folder" && grep -q 'p.naab:2' <<<"$folder" &&
       grep -qx 'Error: Nothing to do here.' <<<"$as_app" && ! grep -qE 'Uncaught|p\.naab' <<<"$as_app"; then
        pass FC-04 "a thrown error: with its place in a folder, in the author's words as an app, exit 1 both"
    else fail FC-04 "a thrown error" "folder ($a): $folder"$'\n'"app ($b): $as_app"$'\n'"$(tail -3 build.log)"; fi
else echo "  SKIP [FC-04] naab-lang build makes no apps on $(uname -s)"; fi

# ---- a failed call -----------------------------------------------------------
if ! command -v python3 >/dev/null; then fail FC-00 "python3 is needed for the stand-in provider"; echo "=== Results: $PASS passed, $FAIL failed ==="; exit 1; fi
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    [ "$FAIL" = 0 ] || { echo "=== Results: $PASS passed, $FAIL failed ==="; exit 1; };;
esac
skip_if_no_stub_support      # Windows: says so and ends the suite
mkdir -p "$W/call"; cd "$W/call" || exit 1
export FC_KEY=made-up
printf 'use agent\nmain {\n    let h = agent.create("helper")\n    print("ANSWER " + agent.send(h, "hello")["content"])\n}\n' > p.naab
# call NAME RESPONSE TRIES [PORT] -> OUT, RC and, on Linux, APP: the same project as an app
call() {
    mkdir -p "$W/st.$1"; printf '{"responses": [%s]}\n' "$2" > "$W/$1.json"
    start_stub "$W/$1.json" "$W/st.$1" || { OUT="the stub did not start"; RC=-1; return; }
    printf '{"version": "3.0", "mode": "enforce", "agents": {"helper": {"provider": "gemini", "model": "m", "api_key_env": "FC_KEY", "api_base": "http://127.0.0.1:%s", "retry": {"max_attempts": %s, "backoff_ms": 1}}}}\n' "${4:-$STUB_PORT}" "$3" > govern.json
    OUT="$(timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?
    APP=""
    if [ "$(uname -s)" = Linux ]; then "$NAAB" build p.naab -o app > build.log 2>&1; APP="$(timeout 60 ./app 2>&1)" || true; fi
    stop_stub
}
call ok '{"content": "hi there"}' 1
if [ "$RC" = 0 ] && grep -q 'ANSWER hi there' <<<"$OUT"; then pass FC-00 "control: a call is answered"
else fail FC-00 "control: the call" "exit $RC"$'\n'"$OUT"; fi

bad1=""; bad3=""; seen=0
kind() {  # NAME RESPONSE ADVICE REASON [PORT]
    call "$1" "$2" 1 "${5:-}"; seen=$((seen+1))
    [ "$RC" = 1 ] && grep -qF -- "- $3" <<<"$OUT" && grep -qF "$4" <<<"$OUT" && [ "$(grep -c 'Help:' <<<"$OUT")" = 1 ] || bad1="$bad1"$'\n'"$1 (exit $RC): $OUT"
    if [ "$(uname -s)" = Linux ]; then
        grep -qF -- "- $3" <<<"$APP" && grep -qF "$4" <<<"$APP" && ! grep -qE 'govern\.json|p\.naab' <<<"$APP" || bad3="$bad3"$'\n'"$1: $APP"
    fi
}
kind key400  '{"status": 400, "error": "API key not valid. Please pass a valid API key."}' 'Check the key in FC_KEY' 'API key not valid'
kind key401  '{"status": 401, "error": "no such key"}' 'Check the key in FC_KEY' 'no such key'
kind limit   '{"status": 429, "error": "quota"}' "The key's limit is used up for now" 'quota'
kind busy    '{"status": 503, "error": "high demand"}' 'The provider is busy or down' 'high demand'
kind model   '{"status": 404, "error": "no model m"}' 'The provider does not have this model' 'no model m'
kind network '{"content": "unused"}' 'Check the network connection' 'Network request failed' 9
kind garbled '{"raw_body": "not json"}' 'The answer could not be read' 'Invalid response from API'
if [ -z "$bad1" ] && [ "$seen" = 7 ]; then pass FC-01 "seven kinds of failure: each its own advice, once, with the reason"
else fail FC-01 "the advice" "$bad1"; fi
if [ "$(uname -s)" != Linux ]; then echo "  SKIP [FC-03] naab-lang build makes no apps on $(uname -s)"
elif [ -z "$bad3" ]; then pass FC-03 "as an app: the same advice, and nothing about govern.json or the program's lines"
else fail FC-03 "the advice in an app" "$bad3"; fi

call twice '{"status": 400, "error": "API key not valid. Please pass a valid API key."}' 3
n=$(find "$W/st.twice" -name 'req_*' | wc -l)
if [ "$RC" = 1 ] && grep -q 'API key not valid' <<<"$OUT" && grep -q 'Check the key in FC_KEY' <<<"$OUT" && [ "$n" -ge 1 ]; then
    pass FC-02 "with three tries a refused key is still said to be refused"
else fail FC-02 "a refused key and more tries" "exit $RC, $n requests"$'\n'"$OUT"; fi

if [ "$(uname -s)" = Linux ]; then
    mkdir -p "$W/st.limit"; printf '{"responses": [{"content": "hi"}]}\n' > "$W/limit.json"; start_stub "$W/limit.json" "$W/st.limit"
    printf 'use agent\nmain {\n    let h = agent.create("helper")\n    for i in 0..3 { try { agent.send(h, "hello") print("ANSWERED") } catch (e) { print("STOPPED " + string(e)) } }\n}\n' > p.naab
    printf '{"version": "3.0", "mode": "enforce", "agent_dispatch": {"hard_stop": {"max_calls_per_run": 1}}, "agents": {"helper": {"provider": "gemini", "model": "m", "api_key_env": "FC_KEY", "api_base": "http://127.0.0.1:%s"}}}\n' "$STUB_PORT" > govern.json
    "$NAAB" build p.naab -o app > build.log 2>&1
    folder="$(timeout 60 "$NAAB" p.naab 2>&1)"; as_app="$(timeout 60 ./app 2>&1)"; stop_stub
    both() { echo "$(grep -c '^ANSWERED' <<<"$1")/$(grep -c '^STOPPED' <<<"$1")/$(grep -c 'agent_dispatch' <<<"$1")"; }
    if [ "$(both "$folder") $(both "$as_app")" = "1/2/1 1/2/0" ]; then pass FC-09 "calls used up: a folder's user is told of the setting, an app's is not"
    else fail FC-09 "calls used up: folder $(both "$folder") (want 1/2/1), app $(both "$as_app") (want 1/2/0)" "$as_app"$'\n'"$(tail -3 build.log)"; fi
else echo "  SKIP [FC-09] naab-lang build makes no apps on $(uname -s)"; fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" = 0 ]
