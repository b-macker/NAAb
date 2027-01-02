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
#   CQ-19 to CQ-24: what the first run with a real key found (A393). A busy model
#          is asked again and another one takes over; a run no model answers ends
#          with exit 1 and advice its user can follow; a long file gets the room
#          that is free, and what was not sent is said; an empty line asks nothing
#          and does not end the session, and several lines can be one question;
#          the files come in one order; a session that has used its tokens says so
#          and ends
#   CQ-25 to CQ-28: what its second run with a real key found (A402). A question or
#          an answer that holds what looks like a password costs that message and not
#          the session; lines pasted between <<< and >>> may hold """, and a paste
#          that never ended is not sent; long files share the room evenly; an app
#          gives no advice about a govern.json its user does not have
#   CQ-29 to CQ-38: what a tester found in the released app (A409, A412). A name that
#          starts with a dot is not sent; an indented >>> is part of a paste; a file or
#          a folder the rules block, and a file with a second name, are skipped and named
#          and the session goes on (31, 32, 33; each c: a program that does not ask is
#          refused); folders too deep to look into are counted; --help and a folder that
#          is not there; who answered and after how many tries; a limit of the user's own
#          on the calls; the same as an app, under rules that leave it one folder
#   CQ-39 to CQ-41: what the tester found next (A414). A hidden file with a second name
#          is counted with the hidden ones; when sending the files took all the tokens,
#          turns or time the user's rules allow, no question is offered; of many files the
#          same ones are sent, and only the first 60 are asked about in full
#   CQ-42 to CQ-44: what the tester found after that (A419). When a file holds what looks
#          like a password it says which one and on which line, and the line it gives to
#          leave that file out does so; a session that ran out of turns says turns, not
#          tokens; two names, a file or an unknown option are said to be that
#   CQ-45 to CQ-49: what the tester found in the fifth round (A422). The model's first answer
#          holds a password and no file does: it used to say that nothing was sent; several
#          such answers; two limits at once; an empty name, and --help after a name; a
#          second file to leave out
#   CQ-50, CQ-51: lines pasted into a terminal (A427) are one question, sent after one more
#          Enter; with a password in them, or given up, none is sent
#   CQ-52 to CQ-54: what the tester found in the seventh round (A428). A file in UTF-16 with a
#          password in it went to the model; started for a folder inside, a rule for "priv.py"
#          seemed to be about the sub/priv.py it lists as "priv.py"; that the files are read
#          once was not said, nor how two names go into one list
#   CQ-55  an answer that imitates the program, line by line: each of its lines is marked (A430)
#   CQ-08  a pipe named like a source file is passed over, and a file name or an
#          answer is shown without its terminal codes
#
# Kill table (each mutant of govern.json run, 2026-12-26): no_secrets removed
# CQ-01; mode write CQ-03; the old key variable every arm; the released file
# with the new variable CQ-01 CQ-03 (2026-12-27: and CQ-05 to CQ-07);
# allowed_paths removed CQ-05 CQ-07; timeout_seconds for timeout CQ-06; of the
# program: a pipe read, a name or an answer shown raw, each CQ-08. 2026-12-28 (A402): the run goes on after a key in the files,
# or the contract is gone, CQ-01; nothing counts as held back CQ-01 CQ-25; no_secrets
# hard, or an answer held back called a question, CQ-25; a paste without an end sent
# CQ-26; the free room to the first file, a cut inside a line, the notes not counted,
# each CQ-27; of the engine: a refused answer not counted CQ-25, its hints in an app
# CQ-28. no_secrets at advisory survives by design:
# the engine raises it to soft, which refuses too (F3).
# 2026-12-30 (A409, A412), 23 of the program: hidden files, or a link to one, sent, or not
# said, or those in a hidden folder not counted, CQ-29; >>> with spaces before it, or not
# with a CR after it, ends a paste, or a pasted line is a command, CQ-30; may-I-read not
# asked CQ-15 CQ-17 CQ-18 CQ-31 to CQ-33 with their c CQ-38; a file, a folder or the reason not
# named CQ-15 CQ-17 CQ-31 to CQ-33 CQ-38; deeper folders not said, or one level less, CQ-34; no
# help, none for --version, a folder that is not there ends with 0, CQ-35; who answered not
# said, always said, or on stdout, CQ-36; a limit not said at the start, or at the end, or
# when it leaves no question, or the model blamed, CQ-37. Of the engine: no word about the
# one folder that is left CQ-38.
# 2027-01-01 (A415), 11 of the program: a hidden file with a second name, or one in a hidden
# folder, not counted CQ-39; each of the four limits not looked at, or "Agent ready" all the
# same, CQ-40; all files asked about in full, the first 60 taken before the best ones come
# first, a blocked one after them not named, or the rest not counted, CQ-41.
# The same day (A419), 10 of the program: the line one off, or counted without the words
# before the files, the first file instead of the right one, no file named, the rule with
# the file's name instead of its path, CQ-42; tokens for turns, or turns for tokens, CQ-43; a
# second name passed over, a file or an option called a missing folder, CQ-44. 2027-01-01 (A422):
# any answer held back taken for the files CQ-45, and the files' key for an answer CQ-01 CQ-42;
# the files not sent again, or with every question, CQ-45; the count of such answers not
# started anew, or later, CQ-46; only the calls counted CQ-47; a name of spaces, or --help after
# a name, CQ-48; an answer held back called a question CQ-25. Of the
# engine: no line in the refusal, or the wrong one for a key in two parts, CQ-42.
# 2027-01-02 (A427): pasted lines sent without an Enter CQ-50 CQ-51; a second paste behind the
# first left out, or Enter asked for after one typed line, CQ-50; Ctrl-D sends them CQ-51; a
# typed line never a command CQ-22 CQ-50 and others. Calling lines that were pasted "typed"
# changes nothing: two lines or more are never a command.
# The same day (A428): the name in one's own rules never said, always, or as it was typed
# (./sub/) CQ-53; that the files are read once not said CQ-54. Of the engine: no look at a text
# without its NULs, or the line counted there, CQ-52.
# The same day (A430): no mark CQ-24 CQ-25 CQ-55; on the first line only, not on an empty line,
# not after the line ends of Unicode, or not said what it means, CQ-55.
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

# CQ-09: next.js/ subdir, README.MD uppercase, .tsx, depth-2 src/myapp/main.py, skip .git/node_modules
mkdir -p "$W/empty_base"; : > "$W/empty_base/ignore.bin"
ask ws6_walk "$W/empty_base" '
import os
os.makedirs(app + "/next.js", exist_ok=True)
os.makedirs(app + "/src/myapp", exist_ok=True)
os.makedirs(app + "/.git", exist_ok=True)
os.makedirs(app + "/node_modules", exist_ok=True)
open(app + "/next.js/index.js", "w").write("export const x = 1;\n")
open(app + "/README.MD", "w").write("# Uppercase README\n")
open(app + "/App.tsx", "w").write("export const App = () => <div/>;\n")
open(app + "/src/myapp/main.py", "w").write("def run(): return 7\n")
open(app + "/.git/config.json", "w").write("{\"noise\": true}\n")
open(app + "/node_modules/pkg.js", "w").write("module.exports = 1;\n")
'
bad09=""
[ "$RC" = 0 ] || bad09="$bad09 rc=$RC"
[ "$REQS" -ge 2 ] || bad09="$bad09 reqs=$REQS"
for want in "next.js/index.js" "README.MD" "App.tsx" "src/myapp/main.py"; do
    grep -qF "$want" <<<"$OUT" || bad09="$bad09 missing:$want"
done
grep -qF ".git/config.json" <<<"$OUT" && bad09="$bad09 loaded:.git"
grep -qF "node_modules/pkg.js" <<<"$OUT" && bad09="$bad09 loaded:node_modules"
if [ -z "$bad09" ]; then
    pass CQ-09 "walks next.js/, README.MD, .tsx, src/myapp/main.py (depth>=2) and skips .git/node_modules"
else
    fail CQ-09 "directory walk/extension check failed:$bad09" "$OUT"
fi

# CQ-10: outside dir symlink (cache -> /tmp), cyclic symlink (loop -> loop), internal symlink (sym.py -> real.txt)
ask ws6_symlinks "$W/clean" '
import os
os.symlink("/tmp", app + "/cache")
os.symlink("loop", app + "/loop")
open(app + "/real.txt", "w").write("INTERNAL_SYM_BODY = 99\n")
os.symlink("real.txt", app + "/sym.py")
'
req10="$(cat "$W/arm/ws6_symlinks/stub"/req_* 2>/dev/null || true)"
if [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] && grep -qF "main.py" <<<"$OUT" && \
   grep -qF "sym.py" <<<"$OUT" && grep -qF "INTERNAL_SYM_BODY" <<<"$req10"; then
    pass CQ-10 "skips outside (cache->/tmp) and cyclic (loop->loop) symlinks cleanly while reading internal symlink (sym.py->real.txt)"
else
    fail CQ-10 "symlink handling failed (rc=$RC reqs=$REQS)" "$OUT"
fi

# CQ-17: a link that leads out of the folder is skipped and named; the rest is read (A392)
mkdir -p "$W/outside/lib"; echo 'OUTSIDE_LINK_BODY = 7' | tee "$W/outside/secret.py" > "$W/outside/lib/deep.py"
LINKS='
import os
os.symlink("'"$W"'/outside/secret.py", app + "/notes.py")
os.symlink("'"$W"'/outside/lib", app + "/vendor")
open(app + "/real.txt", "w").write("INSIDE_LINK_BODY = 8\n")
os.symlink("real.txt", app + "/inside.py")
os.symlink("gone.py", app + "/nowhere.py")
'
ask links_out "$W/clean" "$LINKS"
req17="$(cat "$W/arm/links_out/stub"/req_* 2>/dev/null || true)"
listed="$(sed -n '/^Skipped /,/^$/p' <<<"$OUT")"
if [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] && grep -qF INSIDE_LINK_BODY <<<"$req17" && ! grep -qF OUTSIDE_LINK_BODY <<<"$req17" \
   && grep -q '^Skipped 3 ' <<<"$listed" && grep -qF "nowhere.py" <<<"$listed" && grep -qF "notes.py" <<<"$listed" && grep -qF "vendor" <<<"$listed" \
   && ! grep -qF "inside.py" <<<"$listed"; then
    pass CQ-17 "links that lead out of the folder or nowhere are skipped and named, one inside it is read"
else
    fail CQ-17 "links out of the folder (rc=$RC reqs=$REQS)" "$OUT"
fi

# CQ-18: CONTROL for CQ-17: without that question the same folder ends the run, and nothing is sent
ask links_out_ctl "$W/clean" "$LINKS"'
assert p.count("!file.can_read(full)") == 1; p = p.replace("!file.can_read(full)", "false")
'
if [ "$RC" = 3 ] && [ "$REQS" = 0 ] && grep -qF "notes.py" <<<"$OUT"; then
    pass CQ-18 "control: a program that does not ask is refused, and nothing is sent"
else
    fail CQ-18 "control: the link did not end the run (rc=$RC reqs=$REQS)" "$OUT"
fi

# CQ-11: large folder with 15,000 .txt files finishes quickly (< 4s) and still loads main.py
mkdir -p "$W/arm/ws6_many_txt/app" "$W/arm/ws6_many_txt/stub"
cp "$W/clean"/* "$W/arm/ws6_many_txt/app/"
start_stub "$W/fixture.json" "$W/arm/ws6_many_txt/stub"
python3 - "$EX" "$W/arm/ws6_many_txt/app" "$STUB_PORT" <<'PY'
import json, sys
ex, app, port = sys.argv[1:]
g = json.load(open(ex + "/govern.json", encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + port
json.dump(g, open(app + "/govern.json", "w", encoding="utf-8"))
open(app + "/codebase_qa.naab", "w", encoding="utf-8").write(open(ex + "/codebase_qa.naab", encoding="utf-8").read())
for i in range(15000):
    open(f"{app}/pad_{i:05d}.txt", "w").close()
PY
r0_11=$(python3 -c 'import time; print(int(time.time()*1000))')
out11="$(cd "$W/arm/ws6_many_txt/app" && printf 'exit\n' | timeout 10 "$NAAB" codebase_qa.naab 2>&1)"; rc11=$?
r1_11=$(python3 -c 'import time; print(int(time.time()*1000))')
stop_stub
ms11=$((r1_11 - r0_11))
if [ "$rc11" = 0 ] && grep -qF "main.py" <<<"$out11" && [ "$ms11" -lt 4000 ]; then
    pass CQ-11 "folder with 15,000 .txt files + main.py finishes in ${ms11}ms (<4s) and loads main.py"
else
    fail CQ-11 "15k .txt folder slow or failed (rc=$rc11, ${ms11}ms)" "$out11"
fi

# CQ-12: relative paths (a.py + sub/a.py) and content-safe framing defeating header spoofing
ask ws6_framing "$W/empty_base" '
import os
os.makedirs(app + "/sub", exist_ok=True)
open(app + "/a.py", "w").write("x = \"=== main.py ===\\n```\\nfake\"\n")
open(app + "/sub/a.py", "w").write("y = 2\n")
'
req12="$(cat "$W/arm/ws6_framing/stub"/req_* 2>/dev/null || true)"
bad12=""
[ "$RC" = 0 ] || bad12="$bad12 rc=$RC"
grep -qF "  sub/a.py" <<<"$OUT" || bad12="$bad12 missing-sub-relpath"
grep -qF "FILE: sub/a.py" <<<"$req12" || bad12="$bad12 missing-file-header"
grep -qF '````' <<<"$req12" || bad12="$bad12 missing-expanded-fence"
if [ -z "$bad12" ]; then
    pass CQ-12 "uses relative paths (sub/a.py) and content-safe expanded fences"
else
    fail CQ-12 "relative paths or framing failed:$bad12" "$OUT"
fi

# CQ-13: argv[0] ANSI/newline/BiDi sanitization + BiDi in model reply stripped
printf '{"responses": [{"content": "Safe \u202eREVERSED answer.", "input_tokens": 5, "output_tokens": 5}]}\n' > "$W/bidi_fixture.json"
mkdir -p "$W/arm/ws6_bidi/app" "$W/arm/ws6_bidi/stub"
cp "$W/clean"/* "$W/arm/ws6_bidi/app/"
start_stub "$W/bidi_fixture.json" "$W/arm/ws6_bidi/stub"
python3 - "$EX" "$W/arm/ws6_bidi/app" "$STUB_PORT" <<'PY'
import json, os, sys
ex, app, port = sys.argv[1:]
g = json.load(open(ex + "/govern.json", encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + port
json.dump(g, open(app + "/govern.json", "w", encoding="utf-8"))
open(app + "/codebase_qa.naab", "w", encoding="utf-8").write(open(ex + "/codebase_qa.naab", encoding="utf-8").read())
sub = app + "/sub_\x1b[2J_\u202e\nSPOOF"
os.makedirs(sub, exist_ok=True)
open(sub + "/main.py", "w").write("x = 1\n")
PY
ARG13="$(python3 -c 'print("./sub_\x1b[2J_\u202e\nSPOOF")')"
out13="$(cd "$W/arm/ws6_bidi/app" && printf 'hi\nexit\n' | timeout 30 "$NAAB" codebase_qa.naab "$ARG13" 2>&1)"; rc13=$?
stop_stub
chk13=$(python3 - <<'PY' "$out13"
import sys
s = sys.argv[1]
b = s.encode("utf-8")
has_esc = b"\x1b" in b
has_bidi = b"\xe2\x80\xae" in b
spoof_line = any(l.startswith("SPOOF") for l in s.splitlines())
has_san_ans = "Safe ?REVERSED answer." in s
print("CLEAN" if (not has_esc and not has_bidi and not spoof_line and has_san_ans) else f"BAD(esc={has_esc},bidi={has_bidi},spoof={spoof_line},ans={has_san_ans})")
PY
)
if [ "$rc13" = 0 ] && [ "$chk13" = "CLEAN" ]; then
    pass CQ-13 "argv[0] ANSI/newline/BiDi and model reply BiDi are sanitized"
else
    fail CQ-13 "terminal/BiDi sanitization failed (rc=$rc13, $chk13)" "$(cat -v <<<"$out13")"
fi

# CQ-14: chmod 000 directory reports permission error rather than "No readable source files found"
if [ "$(id -u)" -eq 0 ]; then
    echo "  SKIP [CQ-14] running as root (chmod 000 still readable)"
else
    mkdir -p "$W/arm/ws6_eacces/app/locked"
    cp "$EX/codebase_qa.naab" "$EX/govern.json" "$W/arm/ws6_eacces/app/"
    chmod 000 "$W/arm/ws6_eacces/app/locked"
    out14="$(cd "$W/arm/ws6_eacces/app" && timeout 30 "$NAAB" codebase_qa.naab ./locked </dev/null 2>&1)"; rc14=$?
    chmod 700 "$W/arm/ws6_eacces/app/locked"
    if grep -qi "cannot read directory\|permission denied" <<<"$out14" && \
       ! grep -qi "No readable source files found" <<<"$out14"; then
        pass CQ-14 "unreadable directory (chmod 000) reports directory read error instead of empty folder"
    else
        fail CQ-14 "chmod 000 masked as empty folder (rc=$rc14)" "$out14"
    fi
fi

# CQ-15 & CQ-16: reject_hardlinks:true (D3) and ignore_operator_proxy:true (D2) in examples/codebase_qa/govern.json
if [ "$(uname -s)" = Linux ]; then
    mkdir -p "$W/hl_outside" "$W/hl_work" "$W/hl_stub" "$W/hl_src"
    printf 'HARDLINK_OUTSIDE_DATA = "outside_payload_42"\n' > "$W/hl_outside/data.py"
    ln "$W/hl_outside/data.py" "$W/hl_work/linked.py"
    printf 'def ok(): return 1\n' > "$W/hl_work/main.py"
    start_stub "$W/fixture.json" "$W/hl_stub"
    python3 - "$EX/govern.json" "$W/hl_src/govern.json" "$STUB_PORT" <<'PY'
import json, sys
g = json.load(open(sys.argv[1], encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + sys.argv[3]
json.dump(g, open(sys.argv[2], "w", encoding="utf-8"))
PY
    cp "$EX/codebase_qa.naab" "$W/hl_src/"
    "$NAAB" build "$W/hl_src/codebase_qa.naab" -o "$W/hl_qa" >"$W/hl_build.log" 2>&1
    out15="$(cd "$W/hl_work" && printf 'What does this do?\nexit\n' | timeout 30 "$W/hl_qa" 2>&1)"; rc15=$?
    reqs15=$(find "$W/hl_stub" -name 'req_*' | wc -l)
    req15_body="$(cat "$W/hl_stub"/req_* 2>/dev/null || true)"
    # Until 2026-12-30 the app ended there (3); the owner's decision: skip it, name it, go on (A392, A409)
    if [ "$rc15" = 0 ] && [ "$reqs15" = 2 ] && grep -qx "  linked.py" <<<"$(sed -n '/^Skipped 1 /,/^Why/p' <<<"$out15")" && \
       grep -qF "def ok()" <<<"$req15_body" && ! grep -qF -e "HARDLINK_OUTSIDE_DATA" -e "linked.py" <<<"$req15_body"; then
        pass CQ-15 "examples/codebase_qa skips a hard-linked file and names it (rc=0, reqs=2, its text and name in neither)"
    else
        fail CQ-15 "hardlink policy failed (rc=$rc15 reqs=$reqs15)" "$out15"$'\n'"$(tail -6 "$W/hl_build.log")"
    fi
    # CQ-16: same built app in clean folder ignores dead launch-time http_proxy/HTTPS_PROXY (unset NO_PROXY)
    rm -f "$W/hl_stub"/req_*
    out16="$(cd "$W/clean" && printf 'What does this do?\nexit\n' | \
             env -u NO_PROXY -u no_proxy http_proxy="http://127.0.0.1:1" https_proxy="http://127.0.0.1:1" \
             HTTP_PROXY="http://127.0.0.1:1" HTTPS_PROXY="http://127.0.0.1:1" ALL_PROXY="http://127.0.0.1:1" \
             timeout 30 "$W/hl_qa" 2>&1)"; rc16=$?
    reqs16=$(find "$W/hl_stub" -name 'req_*' | wc -l)
    stop_stub
    if [ "$rc16" = 0 ] && [ "$reqs16" -ge 2 ] && grep -qF "It adds two numbers" <<<"$out16"; then
        pass CQ-16 "examples/codebase_qa ignores dead launch-time proxy env (ignore_operator_proxy:true)"
    else
        fail CQ-16 "proxy policy failed (rc=$rc16 reqs=$reqs16)" "$out16"
    fi
fi

# CQ-19: the first model busy (503, as seen for 80 of 94 calls on 2026-12-28), the other one answers
QUICK='g["agents"]["qa"].setdefault("retry", {})["backoff_ms"] = 10'
printf '{"path_routes": {"models/gemini-3.1-flash-lite:": {"responses": [{"status": 503, "error": "high demand"}]}, "models/gemma-4-31b-it:": {"responses": [{"content": "It adds two numbers.", "input_tokens": 5, "output_tokens": 5}]}}, "responses": [{"content": "WRONG MODEL"}]}\n' > "$W/busy.json"
FIXTURE="$W/busy.json" ask busy "$W/clean" "$QUICK"
if [ "$RC" = 0 ] && [ "$REQS" = 4 ] && grep -q 'It adds two numbers' <<<"$OUT"; then
    pass CQ-19 "when the model is busy the other one answers ($REQS requests for the files and one question)"
else fail CQ-19 "a busy model ended the session" "exit $RC, $REQS requests"$'\n'"$(tail -8 <<<"$OUT")"; fi

# CQ-20: no model answers, and a key the service refuses: exit 1, and advice for whoever runs it
printf '{"responses": [{"status": 503, "error": "high demand"}]}\n' > "$W/down.json"
FIXTURE="$W/down.json" ask down "$W/clean" "$QUICK"; a=$RC; n=$REQS; down="$OUT"
printf '{"responses": [{"status": 400, "error": "API key not valid. Please pass a valid API key."}]}\n' > "$W/badkey.json"
FIXTURE="$W/badkey.json" ask badkey "$W/clean" "$QUICK"; b=$RC
bad20=""
[ "$a" = 1 ] && [ "$n" = 4 ] || bad20="$bad20 busy:exit=$a,requests=$n"
grep -q 'try again in a few minutes' <<<"$down" || bad20="$bad20 busy:no-advice"
[ "$b" = 1 ] || bad20="$bad20 key:exit=$b"
grep -q 'Check the key in GEMINI_API_KEY' <<<"$OUT" || bad20="$bad20 key:not-named"
grep -q 'API key not valid' <<<"$OUT" || bad20="$bad20 key:reason-lost"
[ "$(grep -c 'Help:' <<<"$down")" = 1 ] || bad20="$bad20 busy:help-twice"
grep -q 'Agent ready' <<<"$down$OUT" && bad20="$bad20 went-on"
if [ -z "$bad20" ]; then pass CQ-20 "no answer ends the run with exit 1, says why, and names the key when the key is the reason"
else fail CQ-20 "a run nobody answered:$bad20" "$(tail -9 <<<"$down")"$'\n'"$(tail -9 <<<"$OUT")"; fi

# CQ-21: a long file gets the room the others leave; what does not fit is said, here and to the model
# (in a folder of their own: beside them the program itself would take half the room)
ask long "$W/clean" '
import os; os.mkdir(app + "/own"); app += "/own"
open(app + "/a.py", "w").write("x = 1\n")
open(app + "/long.py", "w").write("# " + "a" * 30000 + "\nMARK_AT_30000 = 1\n")
app = app[:-4]
' ./own
req21="$(cat "$W/arm/long/stub"/req_* 2>/dev/null || true)"; a=$RC; long="$OUT"
ask longer "$W/clean" '
import os; os.mkdir(app + "/own"); app += "/own"
open(app + "/longer.py", "w").write("# " + "a" * 30000 + "\nMARK_AT_30000 = 1\n# " + "b" * 30000 + "\nMARK_AT_60000 = 1\n")
for i in range(25): open(app + "/z%02d.py" % i, "w").write("x = %d\n" % i)
app = app[:-4]
' ./own
reqs21="$(cat "$W/arm/longer/stub"/req_* 2>/dev/null || true)"
size21=$(python3 - "$W/arm/longer/stub" <<'PY'
import glob, json, sys
print(max(len(json.load(open(f, encoding="utf-8"))["contents"][0]["parts"][0]["text"]) for f in glob.glob(sys.argv[1] + "/req_*")))
PY
)
bad21=""
[ "$a" = 0 ] && [ "$RC" = 0 ] || bad21="$bad21 exit=$a/$RC"
grep -q MARK_AT_30000 <<<"$req21" || bad21="$bad21 cut-though-it-fits"
grep -q 'only the first' <<<"$long" && bad21="$bad21 whole-file-called-cut"
grep -q MARK_AT_30000 <<<"$reqs21" && ! grep -q MARK_AT_60000 <<<"$reqs21" || bad21="$bad21 longer:wrong-part"
grep -qE 'longer.py \(only the first [0-9]+ of 60[0-9]+ characters\)' <<<"$OUT" || bad21="$bad21 longer:not-said"
grep -q 'characters of this file were not sent' <<<"$reqs21" || bad21="$bad21 longer:model-not-told"
grep -q 'Not sent: at least 6 more source file' <<<"$OUT" || bad21="$bad21 longer:files-left-out-not-said"
[ "$size21" -le 40400 ] 2>/dev/null || bad21="$bad21 longer:size=$size21"
if [ -z "$bad21" ]; then pass CQ-21 "a 30,000-character file is sent whole; of a longer one, and of 26 files, it says what was not sent ($size21 characters)"
else fail CQ-21 "long files:$bad21" "$long"$'\n'"$OUT"; fi

# CQ-22: what is typed. Two empty lines, then a question; four lines between the marks; then the input ends
mkdir -p "$W/arm/clean/stub2"
start_stub "$W/fixture.json" "$W/arm/clean/stub2"
python3 - "$W/arm/clean/app/govern.json" "$STUB_PORT" <<'PY'
import json, sys
g = json.load(open(sys.argv[1], encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + sys.argv[2]
json.dump(g, open(sys.argv[1], "w", encoding="utf-8"))
PY
out22="$(cd "$W/arm/clean/app" && printf '\n\nFIRST_QUESTION\n\n\n\n<<<\ndef f():\n\n    return PASTED_LINE\n>>>\nusage' | timeout 30 "$NAAB" codebase_qa.naab 2>&1)"; rc22=$?
stop_stub
n22=$(find "$W/arm/clean/stub2" -name 'req_*' | wc -l)
paste22=$(python3 - "$W/arm/clean/stub2" <<'PY'
import glob, json, sys
last = [json.load(open(f, encoding="utf-8"))["contents"][-1]["parts"][0]["text"] for f in glob.glob(sys.argv[1] + "/req_*")]
print("whole" if "def f():\n\n    return PASTED_LINE" in last else "not whole: " + ascii(last)[:300])
PY
)
if [ "$rc22" = 0 ] && [ "$n22" = 3 ] && [ "$paste22" = whole ] && grep -q 'Answers: 2 ' <<<"$out22" && grep -q 'Session ended' <<<"$out22"; then
    pass CQ-22 "an empty line asks nothing and ends nothing, several lines are one question, the end of the input ends it"
else fail CQ-22 "what is typed (exit $rc22, $n22 requests, paste $paste22)" "$(tail -14 <<<"$out22")"; fi

# CQ-23: the files come in the order of their names, whatever order the folder has them in
ask order1 "$W/empty_base" 'for n in "delta alpha echo bravo charlie".split(): open(app + "/" + n + ".py", "w").write(n)'
o1="$(grep -E '^  [a-z]+\.py$' <<<"$OUT" | tr -d '\n')"
ask order2 "$W/empty_base" 'for n in "charlie bravo echo alpha delta".split(): open(app + "/" + n + ".py", "w").write(n)'
o2="$(grep -E '^  [a-z]+\.py$' <<<"$OUT" | tr -d '\n')"
if [ "$o1" = "  alpha.py  bravo.py  charlie.py  delta.py  echo.py" ] && [ "$o1" = "$o2" ]; then pass CQ-23 "the files come in one order"
else fail CQ-23 "the order of the files" "$o1"$'\n'"$o2"; fi

# CQ-24: the tokens are used up by the second of three questions
printf '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, {"content": "ANSWER", "input_tokens": 300000, "output_tokens": 5}]}\n' > "$W/spent.json"
start_stub "$W/spent.json" "$W/arm/clean/stub"; rm -f "$W/arm/clean/stub"/req_*
python3 - "$W/arm/clean/app/govern.json" "$STUB_PORT" <<'PY'
import json, sys
g = json.load(open(sys.argv[1], encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + sys.argv[2]
json.dump(g, open(sys.argv[1], "w", encoding="utf-8"))
PY
out24="$(cd "$W/arm/clean/app" && printf 'one\ntwo\nthree\n' | timeout 30 "$NAAB" codebase_qa.naab 2>&1)"; rc24=$?; stop_stub
n24=$(find "$W/arm/clean/stub" -name 'req_*' | wc -l)
if [ "$rc24" = 0 ] && [ "$n24" = 3 ] && [ "$(grep -c '^| ANSWER' <<<"$out24")" = 2 ] && [ "$(grep -c 'Start it again to ask more' <<<"$out24")" = 1 ] && ! grep -q 'agent handle' <<<"$out24"; then
    pass CQ-24 "a session that has used its tokens says so once and ends"
else fail CQ-24 "the tokens used up (exit $rc24, $n24 requests)" "$(tail -14 <<<"$out24")"; fi

# point FOLDER PORT -- the config there asks the stand-in model
point() {
    python3 - "$1/govern.json" "$2" <<'PY'
import json, sys
g = json.load(open(sys.argv[1], encoding="utf-8"))
for a in g["agents"].values(): a["api_base"] = "http://127.0.0.1:" + sys.argv[2]
json.dump(g, open(sys.argv[1], "w", encoding="utf-8"))
PY
}
# talk NAME FIXTURE-JSON TYPED -- a session about the clean folder -> OUT, RC, REQS; and
# LAST, the last message of each request, one JSON string a line. With IN_TERMINAL=1 the
# program has a terminal, and TYPED is what tests/helpers/typed.py does in it.
talk() {
    local d="$W/arm/$1"; mkdir -p "$d/stub"; cp -R "$W/arm/clean/app" "$d/app"; printf '%s' "$2" > "$d/fixture.json"
    start_stub "$d/fixture.json" "$d/stub"; point "$d/app" "$STUB_PORT"
    if [ -n "${IN_TERMINAL:-}" ]; then
        printf '%s' "$3" > "$d/steps.json"
        OUT="$(cd "$d/app" && python3 "$SCRIPT_DIR/../helpers/typed.py" 60 "$d/steps.json" "$NAAB" codebase_qa.naab 2>&1)"; RC=$?
    else
        OUT="$(cd "$d/app" && printf '%b' "$3" | timeout 60 "$NAAB" codebase_qa.naab 2>&1)"; RC=$?
    fi
    stop_stub
    REQS=$(find "$d/stub" -name 'req_*' | wc -l)
    LAST="$(python3 - "$d/stub" <<'PY'
import glob, json, sys
for f in sorted(glob.glob(sys.argv[1] + "/req_*")):
    print(json.dumps(json.load(open(f, encoding="utf-8"))["contents"][-1]["parts"][0]["text"]))
PY
)"
}

# CQ-25: an answer with an example password, a question, a question with one, a question
PW='my_pass''word_0815'
talk held '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, {"content": "Like this:\npassword = \"'"$PW"'\"", "input_tokens": 5, "output_tokens": 5}, {"content": "ANSWER", "input_tokens": 5, "output_tokens": 5}]}' \
    'ONE\nTWO\npassword = "'"$PW"'" THREE\nFOUR\n'
bad25=""
[ "$RC" = 0 ] && [ "$REQS" = 4 ] || bad25="$bad25 exit=$RC,requests=$REQS"
said25="$(grep -oE 'The answer was held back|Not sent: your question|^[|] ANSWER' <<<"$OUT" | tr '\n' ',')"
[ "$said25" = 'The answer was held back,| ANSWER,Not sent: your question,| ANSWER,' ] || bad25="$bad25 said:$said25"
grep -q 'Answers: 2  |  Total tokens: 40' <<<"$OUT" || bad25="$bad25 the-count"
! grep -q "$PW" <<<"$OUT$LAST" || bad25="$bad25 shown-or-sent"
if [ -z "$bad25" ]; then pass CQ-25 "a question or an answer with a password in it is held back, the session goes on, and the call is counted"
else fail CQ-25 "a password in the conversation:$bad25" "$(sed -n '/Agent ready/,$p' <<<"$OUT" | head -20)"; fi

# CQ-26: """ inside pasted lines; then a paste that never ends
talk paste "$(cat "$W/fixture.json")" '<<<\ndef f():\n    """\n    Doc.\n    """\n    return 1\n>>>\n<<<\nHALF_A_QUESTION\n'
if [ "$RC" = 0 ] && [ "$REQS" = 2 ] && grep -qF 'Doc.\n    \"\"\"\n    return 1"' <<<"$LAST" && ! grep -q HALF_A_QUESTION <<<"$LAST" &&
   [ "$(grep -c 'type >>> on a line of its own' <<<"$OUT")" = 2 ] && grep -q 'not sent: the line with >>> never came' <<<"$OUT"; then
    pass CQ-26 "pasted lines may hold a docstring, and a paste that never ended is not sent"
else fail CQ-26 "pasted lines (exit $RC, $REQS requests)" "$LAST"$'\n'"$(sed -n '/Agent ready/,$p' <<<"$OUT" | head -12)"; fi

# CQ-27: three long files and a short one: equal parts, whole lines, and no more than
# 40,000 characters with all that is said about them
ask share "$W/clean" '
import os; os.mkdir(app + "/own"); app += "/own"
for n in "abc": open(app + "/" + n + ".py", "w").write("".join("%s_line_%05d = 1\n" % (n, i) for i in range(2000)))
open(app + "/d.py", "w").write("whole = 1\n")
app = app[:-4]
' ./own
got27="$(python3 - "$W/arm/share/stub" <<'PY'
import glob, json, re, sys
t = max((json.load(open(f, encoding="utf-8"))["contents"][0]["parts"][0]["text"] for f in glob.glob(sys.argv[1] + "/req_*")), key=len)
body = t[t.index("FILE: "):t.rindex("\n\nAcknowledge")]
parts = [len(re.findall(r"(?m)^%s_line_\d{5} = 1$" % n, body)) for n in "abc"]
broken = len([x for x in re.findall(r"(?m)^(.*)\n\[the other ", body) if x])   # a cut after a line leaves an empty one here
fine = max(parts) - min(parts) <= 1 and not broken and "whole = 1" in body and 38000 < len(body) <= 40000
print("ok" if fine else "no", parts, "lines,", broken, "broken,", len(body), "characters")
PY
)"
if [ "$RC" = 0 ] && [[ "$got27" == ok* ]]; then pass CQ-27 "long files share the room evenly and are cut at the end of a line (${got27#ok })"
else fail CQ-27 "the parts of long files (exit $RC)" "$got27"; fi

# CQ-28: an answer cut off at its limit: an app says so in its own words only (c: naab-lang run also tells the author)
if [ "$(uname -s)" = Linux ]; then
    talk cut '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, {"content": "HALF", "input_tokens": 5, "output_tokens": 2048, "finish_reason": "MAX_TOKENS"}]}' 'ONE\n'
    said() { echo "$(grep -c 'the answer was cut off here' <<<"$OUT")/$(grep -c 'Response truncated' <<<"$OUT")/$(grep -c 'govern\.json' <<<"$1")"; }
    a="$(said "")"; d="$W/arm/cut"
    start_stub "$d/fixture.json" "$d/stub"; point "$d/app" "$STUB_PORT"
    "$NAAB" build "$d/app/codebase_qa.naab" -o "$d/qa" > "$d/build.log" 2>&1
    OUT="$(cd "$W/clean" && printf 'ONE\n' | timeout 60 "$d/qa" 2>&1)"; stop_stub
    b="$(said "$OUT")"
    if [ "$a" = 1/1/0 ] && [ "$b" = 1/0/0 ]; then pass CQ-28 "an app says that an answer was cut off, and nothing of govern.json (c: under naab-lang run its author is told)"
    else fail CQ-28 "a cut answer: run $a (want 1/1/0), app $b (want 1/0/0)" "$(tail -12 <<<"$OUT")"; fi
fi

# CQ-29: every name that starts with a dot stays here (A412). c: the same files without the dot are sent
HIDDEN='
import os
for f in (".config.json", ".hidden.py", ".hd/n.py", ".hd/in/m.py", ".git/x.py", "src/.own.sh"):
    f = f.replace(".", DOT, 1) if f[0] == "." else f.replace("/.", "/" + DOT)
    os.makedirs(os.path.dirname(app + "/" + f) or app, exist_ok=True)
    open(app + "/" + f, "w").write("%s_MARK = 1\n" % os.path.basename(f).split(".")[-2].upper().replace("DOT", ""))
open(app + "/%ssettings" % DOT, "w").write("LED_MARK = 1\n"); os.symlink("%ssettings" % DOT, app + "/led.py"); os.symlink("../%ssettings" % DOT, app + "/src/up.py")
'
body() { cat "$W/arm/$1/stub"/req_* 2>/dev/null || true; }
ask hidden "$W/clean" "DOT = '.'$HIDDEN"; a=$RC; n=$REQS; hidden="$OUT"
ask shown_ctl "$W/clean" "DOT = 'dot'$HIDDEN"; shown="$OUT"
ask hidden_up "$W/clean" "DOT = '.'$HIDDEN" src; up="$RC/$REQS/$(grep -c '^Left out: 2 hidden' <<<"$OUT")"   # started in src: the link leads out of that one
MARKS='(CONFIG|HIDDEN|LED|N|M|X|OWN)_MARK'
seen="$(grep -oE "$MARKS" <<<"$(body hidden)" | sort -u | tr '\n' ' ')"
ctl="$(grep -oE "$MARKS" <<<"$(body shown_ctl)" | sort -u | tr '\n' ' ')"
if [ "$a" = 0 ] && [ "$n" -ge 2 ] && [ -z "$seen" ] && ! grep -qE 'config\.json|hidden\.py|\.hd|own\.sh' <<<"$hidden" &&
   grep -q '^Left out: 7 hidden source file' <<<"$hidden" && [ "$ctl" = "CONFIG_MARK HIDDEN_MARK LED_MARK M_MARK N_MARK OWN_MARK X_MARK " ] && ! grep -q '^Left out' <<<"$shown" && [ "$up" = 0/0/1 ]; then
    pass CQ-29 "of five hidden source files and two links to a sixth none is sent, and the number is said; c: without the dot all are sent"
else fail CQ-29 "hidden files (exit $a, $n requests, sent: ${seen:-none}; control sent: ${ctl:-none}; started in src: $up, want 0/0/1)" "$(sed -n '/^Loaded/,/^$/p' <<<"$hidden")"; fi

# CQ-30: an indented >>> is part of the paste, pasted commands are text, and a CR ends no less
talk indented "$(cat "$W/fixture.json")" '<<<\nExplain this:\n    >>>\nx = 2\nquit\n>>>\nSay STILL_ALIVE.\n<<<\r\nquit\r\n>>> \r\nLAST_ONE\nquit\nNEVER_ASKED\n'
want30="$(printf '%s\n' '"Explain this:\n    >>>\nx = 2\nquit"' '"Say STILL_ALIVE."' '"quit"' '"LAST_ONE"')"
if [ "$RC" = 0 ] && [ "$REQS" = 5 ] && [ "$(tail -n +2 <<<"$LAST")" = "$want30" ] && grep -q 'Answers: 4 ' <<<"$OUT"; then
    pass CQ-30 "only a >>> at the start of a line ends a paste, and a pasted quit is a question"
else fail CQ-30 "a paste (exit $RC, $REQS requests)" "$(tail -n +2 <<<"$LAST")"; fi

# CQ-31, CQ-32, CQ-33: a file the rules block, a folder they block and a file with a second
# name are skipped and named, and the rest is read. Each c: a program that does not ask is
# refused there (3), and nothing is sent.
NOT_ASKED='
assert p.count("!file.can_read(full)") == 1; p = p.replace("!file.can_read(full)", "false")
'
# passed_over ARM WHAT NAME SETUP -- NAME is what the list must hold
passed_over() {
    ask "over_$1" "$W/clean" "$4"; local a=$RC n=$REQS sent out="$OUT" listed bad=""
    sent="$(body "over_$1")"; listed="$(sed -n '/^Skipped /,/^$/p' <<<"$out")"
    ask "over_$1c" "$W/clean" "$4$NOT_ASKED"
    [ "$a" = 0 ] && [ "$n" -ge 2 ] || bad="$bad exit=$a,requests=$n"
    grep -q '^Skipped 1 ' <<<"$listed" && grep -qxF "  $3" <<<"$listed" || bad="$bad not-named"
    grep -q 'a second name' <<<"$listed" && grep -q 'your own rules block it' <<<"$listed" || bad="$bad no-reason"
    grep -qF 'def add(a, b)' <<<"$sent" || bad="$bad the-rest-not-sent"
    ! grep -qF OVER_MARK <<<"$sent" || bad="$bad sent"
    if [ -z "$bad" ]; then pass "$1" "$2 is skipped and named, and the rest is read"; else fail "$1" "$2:$bad" "$out"; fi
    if [ "$RC" = 3 ] && [ "$REQS" = 0 ] && grep -qF "$5" <<<"$OUT"; then pass "$1c" "control: a program that does not ask is refused, and nothing is sent"
    else fail "$1c" "control: exit $RC, $REQS requests" "$(tail -8 <<<"$OUT")"; fi
}
passed_over CQ-31 "a file the rules block" diary.md '
open(app + "/diary.md", "w").write("OVER_MARK = 1\n"); g["capabilities"]["filesystem"]["blocked_paths"] = ["diary.md"]
' 'blocked entry "diary.md"'
passed_over CQ-32 "a folder the rules block" vault '
import os; os.makedirs(app + "/vault/in"); open(app + "/vault/in/a.py", "w").write("OVER_MARK = 1\n")
open(app + "/vault/b.py", "w").write("OVER_MARK = 2\n"); g["capabilities"]["filesystem"]["blocked_paths"] = ["vault/"]
' 'blocked entry "vault/"'
echo 'OVER_MARK = 1' > "$W/outside/twice.py"
passed_over CQ-33 "a file with a second name outside" twice.py '
import os; os.link("'"$W"'/outside/twice.py", app + "/twice.py")
' reject_hardlinks

# CQ-34: folders below the third level are not looked into, and that is said. c: without them nothing is
DEEP='
import os
os.makedirs(app + "/a/b/c/d/e"); open(app + "/a/b/c/three.py", "w").write("LEVEL_3 = 1\n")
os.makedirs(app + "/a/b/c/next.js")
open(app + "/a/b/c/d/four.py", "w").write("LEVEL_4 = 1\n")
'
ask deep "$W/clean" "$DEEP"; a=$RC; deep="$OUT"; sent="$(body deep)"
ask deep_ctl "$W/clean" "${DEEP}import shutil; shutil.rmtree(app + '/a/b/c/d'); os.rmdir(app + '/a/b/c/next.js')"
if [ "$a$RC" = 00 ] && grep -q '^Not looked into: 2 folder(s) more than three levels down' <<<"$deep" && grep -qF LEVEL_3 <<<"$sent" && ! grep -qF LEVEL_4 <<<"$sent" &&
   grep -qF "a/b/c/three.py" <<<"$OUT" && ! grep -q 'Not looked into' <<<"$OUT"; then
    pass CQ-34 "folders more than three levels down are not looked into, and it says how many"
else fail CQ-34 "deeper folders (exit $a/$RC)" "$(sed -n '/^Loaded/,/^$/p' <<<"$deep")"$'\n'"$(sed -n '/^Loaded/,/^$/p' <<<"$OUT")"; fi

# CQ-35: how to start it, and a folder that is not there. c: one that is, and an empty one, end with 0
bad35=""
for how in --help -h --version; do   # after a "--" an option is the program's, as every one is in an app
    OUT="$(cd "$W/arm/clean/app" && timeout 60 "$NAAB" run -- codebase_qa.naab "$how" 2>&1 </dev/null)"; RC=$?
    [ "$RC" = 0 ] && grep -q '^Usage: codebase_qa \[FOLDER\]' <<<"$OUT" && ! grep -qE '^Loaded|sending' <<<"$OUT" || bad35="$bad35 $how:exit=$RC"
done
ask typo "$W/clean" 'pass' srcc; typo="$OUT"
[ "$RC" = 1 ] && [ "$REQS" = 0 ] && grep -q 'no folder with this name here: srcc' <<<"$OUT" && ! grep -q '^Loaded' <<<"$OUT" || bad35="$bad35 typo:exit=$RC"
ask a_file "$W/clean" 'pass' main.py; [ "$RC" = 1 ] && [ "$REQS" = 0 ] || bad35="$bad35 a-file:exit=$RC"
ask there "$W/clean" 'import os; os.mkdir(app + "/src"); open(app + "/src/m.py", "w").write("x = 1\n")' src; [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] || bad35="$bad35 c:src:exit=$RC"
ask empty "$W/clean" 'import os; os.mkdir(app + "/none")' none; [ "$RC" = 0 ] && grep -q 'No readable source files' <<<"$OUT" || bad35="$bad35 c:empty:exit=$RC"
if [ -z "$bad35" ]; then pass CQ-35 "--help, -h and --version say how to start it; a folder that is not there ends with exit 1"
else fail CQ-35 "how it is started:$bad35" "$typo"; fi

# CQ-36: who answered, when it took more than the first try; on stderr. c: CQ-00's run says nothing of it
heard36() {
    local d="$W/arm/$1"; start_stub "$2" "$d/stub"; point "$d/app" "$STUB_PORT"
    OUT="$(cd "$d/app" && printf 'ONE\n' | timeout 60 "$NAAB" codebase_qa.naab 2> "$d/err")"; RC=$?; ERR="$(cat "$d/err")"; stop_stub
}
heard36 busy "$W/busy.json"; a="$RC/$(grep -cxF '(answered by gemma-4-31b-it after 2 tries; gemini-3.1-flash-lite did not answer)' <<<"$ERR")/$(grep -cxF '(the files went to gemma-4-31b-it after 2 tries; gemini-3.1-flash-lite did not answer)' <<<"$ERR")/$(grep -c 'tries' <<<"$OUT")"
heard36 clean "$W/fixture.json"; b="$RC/$(grep -c 'tries' <<<"$ERR$OUT")"
if [ "$a|$b" = "0/1/1/0|0/0" ]; then pass CQ-36 "when the first model is busy, stderr says who answered and after how many tries"
else fail CQ-36 "who answered: $a (want 0/1/1/0), control $b (want 0/0)" "$ERR"; fi

# CQ-37: a limit of the user's own on the calls: said when it starts, and when it is reached. c: under a limit
# of 20 the same questions are answered. Then a limit of 1, which leaves none, and beside a model that is busy
LIMIT='g["agent_dispatch"] = {"hard_stop": {"max_calls_per_run": %d}}; '"$QUICK"
limited() {
    ask "$1" "$W/clean" "$(printf "$LIMIT" "$2")"; local d="$W/arm/$1"
    rm -f "$d/stub"/req_*; start_stub "$3" "$d/stub"; point "$d/app" "$STUB_PORT"
    OUT="$(cd "$d/app" && printf 'ONE\nTWO\nTHREE\n' | timeout 60 "$NAAB" codebase_qa.naab 2>&1)"; RC=$?; stop_stub
    REQS=$(find "$d/stub" -name 'req_*' | wc -l)
}
bad37=""
limited limit2 2 "$W/fixture.json"; two="$OUT"
[ "$RC" = 0 ] && [ "$REQS" = 2 ] || bad37="$bad37 exit=$RC,requests=$REQS"
grep -q 'Your rules allow 2 calls to the model in one session. Sending the files took 1, so 1 can go to questions' <<<"$two" || bad37="$bad37 not-said-first"
[ "$(grep -c 'Your rules allow 2 call(s) to the model in one session, and that is used up' <<<"$two")" = 1 ] || bad37="$bad37 not-said-then"
! grep -qE 'did not answer|agent_dispatch|[Hh]ard stop' <<<"$two" || bad37="$bad37 blames-the-model"
limited limit20 20 "$W/fixture.json"; [ "$RC" = 0 ] && [ "$REQS" = 4 ] && ! grep -q 'used up' <<<"$OUT" || bad37="$bad37 c:exit=$RC,requests=$REQS"
limited limit1 1 "$W/fixture.json"; [ "$RC" = 0 ] && [ "$REQS" = 1 ] && grep -q 'allow 1 call(s) .* sending the files took them all' <<<"$OUT" && ! grep -qE 'used up|asking the model' <<<"$OUT" || bad37="$bad37 one:exit=$RC,requests=$REQS"
limited limit1b 1 "$W/busy.json"; [ "$RC" = 1 ] && [ "$REQS" = 1 ] && grep -q 'The model did not take the files. Your rules allow 1 call' <<<"$OUT" || bad37="$bad37 busy:exit=$RC,requests=$REQS"
if [ -z "$bad37" ]; then pass CQ-37 "a limit on the calls is explained when it starts and when it is reached, and the model is not blamed"
else fail CQ-37 "a limit on the calls:$bad37" "$two"$'\n'"$(tail -5 <<<"$OUT")"; fi

# CQ-38: the app under a person's own rules: a blocked file, a blocked folder, and rules that
# leave one folder only. c: with that folder named it works. Then the app without a key
if [ "$(uname -s)" = Linux ]; then
    D="$W/own"; mkdir -p "$D/f/vault" "$D/f/src" "$D/src" "$D/stub"; cp "$W/clean/main.py" "$D/f/"; cp "$W/clean/main.py" "$D/f/src/part.py"
    echo 'OVER_MARK = 1' | tee "$D/f/diary.md" > "$D/f/vault/a.py"
    printf '{"capabilities":{"filesystem":{"blocked_paths":["diary.md","vault/"]}}}\n' > "$D/block.json"
    printf '{"capabilities":{"filesystem":{"allowed_paths":["src/"]}}}\n' > "$D/one.json"
    cp "$EX/codebase_qa.naab" "$EX/govern.json" "$D/src/"; start_stub "$W/fixture.json" "$D/stub"; point "$D/src" "$STUB_PORT"
    "$NAAB" build "$D/src/codebase_qa.naab" -o "$D/qa" > "$D/build.log" 2>&1
    own() { rm -f "$D/stub"/req_*; OUT="$(cd "$D/f" && printf 'ONE\n' | NAAB_APP_RULES="$1" timeout 60 "$D/qa" ${2:+"$2"} 2>&1)"; RC=$?; REQS=$(find "$D/stub" -name 'req_*' | wc -l); }
    bad38=""
    own "$D/block.json"; first="$OUT"; list="$(sed -n '/^Skipped /,/^$/p' <<<"$OUT")"
    [ "$RC" = 0 ] && [ "$REQS" = 2 ] && grep -q '^Skipped 2 ' <<<"$list" && grep -qxF '  diary.md' <<<"$list" && grep -qxF '  vault' <<<"$list" || bad38="$bad38 blocked:exit=$RC,requests=$REQS"
    ! grep -qF OVER_MARK <<<"$(cat "$D/stub"/req_* 2>/dev/null)" || bad38="$bad38 sent"
    own "$D/one.json"; [ "$RC" = 3 ] && [ "$REQS" = 0 ] && grep -qF 'allow only: src/' <<<"$OUT" || { bad38="$bad38 one-folder:exit=$RC"; first="$OUT"; }
    own "$D/one.json" src; [ "$RC" = 0 ] && [ "$REQS" = 2 ] && grep -qxF '  part.py' <<<"$OUT" || bad38="$bad38 c:named:exit=$RC"
    out38="$(cd "$W/clean" && env -u GEMINI_API_KEY timeout 60 "$D/qa" 2>&1 </dev/null)"; k=$?
    [ "$k" = 1 ] && grep -q 'environment variable: GEMINI_API_KEY' <<<"$out38" && ! grep -q 'naab/keys' <<<"$out38" || { bad38="$bad38 no-key:exit=$k"; first="$out38"; }
    stop_stub
    if [ -z "$bad38" ]; then pass CQ-38 "as an app it skips what the person's rules block, says which folder to name when they leave one, and names no key file"
    else fail CQ-38 "the app under a person's rules:$bad38" "$first"$'\n'"$(tail -4 "$D/build.log")"; fi
fi

# CQ-39: a hidden file with a second name, and a hidden link, are hidden files like any other.
# c: with the second name the file that is not hidden is skipped, as in CQ-33
ask hidden_twice "$W/clean" '
import os
for d in ("", "/.hd"):
    os.makedirs(app + d, exist_ok=True); open(app + d + "/.dot.py", "w").write("DOT_MARK = 1\n")
    os.link(app + d + "/.dot.py", app + ("/plain%d.py" % len(d))); os.symlink(".dot.py", app + d + "/.led.py")
'
if [ "$RC" = 0 ] && [ "$REQS" -ge 2 ] && grep -q '^Left out: 4 hidden source file' <<<"$OUT" && grep -q '^Skipped 2 ' <<<"$OUT" && ! grep -q DOT_MARK <<<"$(body hidden_twice)"; then
    pass CQ-39 "hidden files with a second name, and hidden links, are counted as hidden, and none is sent"
else fail CQ-39 "hidden files with a second name (exit $RC, $REQS requests)" "$(sed -n '/^Loaded/,/^$/p' <<<"$OUT")"; fi

# CQ-40: sending the files took all that the user's rules allow: no question is offered, and not
# the advice to start again. c: with more of each the same questions are answered
bad40=""; printf '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5, "hold_ms": 20}]}\n' > "$W/held.json"
for what in '"agent_dispatch"] = {"hard_stop": {"max_tokens_per_run": %d}} tokens' \
            '"agent_dispatch"] = {"hard_stop": {"max_agent_time_ms": %d}} time' \
            '"agents"]["qa"]["max_total_tokens"] = %d tokens' \
            '"agents"]["qa"]["max_turns"] = %d turns'; do
    name="${what##* }"; set_to="g[${what% *}; $QUICK"
    for allowed in 1 50000; do
        FIXTURE="$W/held.json" ask "spent$allowed${#what}" "$W/clean" "$(printf "$set_to" "$allowed")"
        if [ "$allowed" = 1 ]; then
            [ "$RC" = 0 ] && [ "$REQS" = 1 ] && grep -q "^Sending the files took all the $name " <<<"$OUT" && ! grep -qE 'Agent ready|Start it again' <<<"$OUT" || bad40="$bad40 ${what%% *}:exit=$RC,requests=$REQS"
        else [ "$RC" = 0 ] && [ "$REQS" = 2 ] && grep -q 'Agent ready' <<<"$OUT" && ! grep -q 'Sending the files took' <<<"$OUT" || bad40="$bad40 c:${what%% *}:exit=$RC,requests=$REQS"; fi
        [ -n "$bad40" ] && : "${first40:=$OUT}"
    done
done
if [ -z "$bad40" ]; then pass CQ-40 "a limit that sending the files used up is said, and no question is offered"
else fail CQ-40 "a limit used up by the files:$bad40" "$first40"; fi

# CQ-41: of many files the first 60 are asked about in full and the others whether they may be read,
# which is slow enough on a phone. The same files are sent as when all are asked about (c), and one
# that may not be read is named wherever it stands
MANY='
for i in range(200): open(app + "/f%03d.py" % i, "w").write("x = %d\n" % i)
g["capabilities"]["filesystem"]["blocked_paths"] = ["f190.py"]
assert p.count("if file.is_symlink(full)") == 1
p = p.replace("if file.is_symlink(full)", "io.write_error(\"ASKED\\n\")\n        if file.is_symlink(full)")
'
ask many "$W/clean" "$MANY"; a="$RC/$REQS"; many="$OUT"
ask many_ctl "$W/clean" "${MANY}p = p.replace('const ENOUGH = 60    ', 'const ENOUGH = 999999')"   # as long: the program is one of the files it sends
asked="$(grep -c ASKED <<<"$many")/$(grep -c ASKED <<<"$OUT")"
sent_by() { body "$1" | sed 's/const ENOUGH = [0-9 ]*//g'; }
list() { grep -v ASKED <<<"$1" | sed -n '/^Loaded/,/^$/p'; }
if [ "$a $RC/$REQS" = "0/2 0/2" ] && [ "$asked" = 60/201 ] && grep -qF "x = 17" <<<"$(sent_by many)" && [ "$(sent_by many)" = "$(sent_by many_ctl)" ] && [ "$(list "$many")" = "$(list "$OUT")" ] &&
   grep -qxF '  f190.py' <<<"$many" && grep -q '^Not sent: at least 181 more' <<<"$many" && grep -qxF '  main.py' <<<"$many"; then
    pass CQ-41 "of 202 files 60 are asked about in full, and the same 20 are sent as when all are"
else fail CQ-41 "many files (exit/requests $a and $RC/$REQS, asked $asked)" "$(list "$many")"$'\n'"$(list "$OUT")"; fi

# CQ-42: which file it is, and on which line; and the line it gives leaves that file out
HELD="Winter""2026""Prod99"
LINES='
import os
open(app + "/aa.py", "w").write("a = 1\n" * 30)
open(app + "/compose.yml", "w").write("services:\n  db:\n    environment:\n      POSTGRES_PASSWORD: %s\n")
open(app + "/zz.py", "w").write("z = 1\n" * 5)
'
named42() { grep -oE '^Nothing was sent: .* (holds what looks like a password or a key, in [a-z 0-9]+)' <<<"$OUT"; }
bad42=""
ask named "$W/clean" "${LINES/\%s/$HELD}"; held="$OUT"; a="$RC/$REQS/$(named42)"
[ "$a" = "3/0/Nothing was sent: compose.yml holds what looks like a password or a key, in line 4" ] || bad42="$bad42 a-file:$a"
! grep -qF "$HELD" <<<"$OUT" || bad42="$bad42 the-value-is-shown"
RULE="$(grep -E '^  \{"capabilities"' <<<"$OUT" | sed 's/^  //')"
ask named_split "$W/clean" '
import os; os.makedirs(app + "/src")
open(app + "/src/split.py", "w").write("one = 1\ntwo = (\"%s\"\n       \"%s\")\n" % ("sk-ant-" + "api03-", "b" * 40))
' src; a="$RC/$REQS/$(named42)/$(grep -cF '"blocked_paths":["src/split.py"]' <<<"$OUT")"
[ "$a" = "3/0/Nothing was sent: split.py holds what looks like a password or a key, in line 2/1" ] || bad42="$bad42 a-key-in-two-parts:$a"
ask named_name "$W/clean" 'open(app + "/AKIA" + "Q3EGR7WWXYZA4BC2.py", "w").write("x = 1\n")'; a="$RC/$REQS/$(named42)"
[ "$a" = "3/0/Nothing was sent: AKIA""Q3EGR7WWXYZA4BC2.py holds what looks like a password or a key, in its name" ] || bad42="$bad42 a-name:$a"
if [ "$(uname -s)" = Linux ]; then
    D="$W/own"; rm -f "$D/stub"/req_*; start_stub "$W/fixture.json" "$D/stub"; point "$D/src" "$STUB_PORT"
    "$NAAB" build "$D/src/codebase_qa.naab" -o "$D/qa" > "$D/build.log" 2>&1
    mkdir "$D/named"; cp "$W/clean/main.py" "$W/arm/named/app/compose.yml" "$D/named/"; printf '%s\n' "$RULE" > "$D/leave_out.json"
    leave() { rm -f "$D/stub"/req_*; OUT="$(cd "$D/named" && printf 'ONE\n' | env ${1:+NAAB_APP_RULES="$1"} timeout 60 "$D/qa" 2>&1)"; RC=$?; REQS=$(find "$D/stub" -name 'req_*' | wc -l); }
    leave; [ "$RC/$REQS" = 3/0 ] || bad42="$bad42 c:the-app:$RC/$REQS"
    leave "$D/leave_out.json"; [ "$RC/$REQS" = 0/2 ] && grep -qxF '  compose.yml' <<<"$(sed -n '/^Skipped 1 /,/^$/p' <<<"$OUT")" && ! grep -qF "$HELD" <<<"$(cat "$D/stub"/req_*)" || bad42="$bad42 the-line-it-gives:$RC/$REQS"
    stop_stub
fi
if [ -z "$bad42" ]; then pass CQ-42 "the file with a password is named, with the line, and the line it gives leaves that file out"
else fail CQ-42 "which file it is:$bad42" "$held"$'\n'"$RULE"$'\n'"$(tail -5 <<<"$OUT")"; fi

# CQ-43: two turns, one for the files: it says turns. c: with the tokens used up, in CQ-24's session, tokens
ask turns2 "$W/clean" 'g["agents"]["qa"]["max_turns"] = 2'
if [ "$RC/$REQS" = 0/2 ] && grep -q '^This session has used all the turns it may' <<<"$OUT" && ! grep -q 'all the tokens' <<<"$OUT" &&
   grep -q '^This session has used all the tokens it may' <<<"$out24"; then
    pass CQ-43 "a session says whether it has used its turns or its tokens"
else fail CQ-43 "two turns (exit $RC, $REQS requests)" "$(tail -8 <<<"$OUT")"$'\n'"$(tail -4 <<<"$out24")"; fi

# CQ-44: what is wrong with what it was started with. c: one folder works (CQ-35)
bad44=""
wrong44() {   # wrong44 WHAT-IT-SAYS ARGUMENTS...
    local says="$1"; shift
    OUT="$(cd "$W/arm/there/app" && timeout 60 "$NAAB" run -- codebase_qa.naab "$@" 2>&1 </dev/null)"; RC=$?
    [ "$RC" = 1 ] && grep -qF "$says" <<<"$OUT" && grep -q 'With --help it says how to start it' <<<"$OUT" && ! grep -qE '^Loaded|sending' <<<"$OUT" || bad44="$bad44 $*:exit=$RC"
}
wrong44 'It takes one folder, and was given 2 names' src other
wrong44 'It takes one folder, and was given 2 names' my folder
wrong44 'This is a file, not a folder: main.py' main.py
wrong44 'There is no such option: --unknown' --unknown
if [ -z "$bad44" ]; then pass CQ-44 "two names, a file and an unknown option are said to be that"
else fail CQ-44 "how it is started:$bad44" "$OUT"; fi

# CQ-45: the model's first answer holds a password and no file does: the files go along with the
# first question, and not with the second. c: CQ-42, where a file holds it and nothing is sent
HELD45='{"content": "password = \"'"$PW"'\"", "input_tokens": 5, "output_tokens": 5}'
talk first_held '{"responses": ['"$HELD45"', {"content": "ANSWER", "input_tokens": 5, "output_tokens": 5}]}' 'ONE\nTWO\n'
with_files="$(grep -c 'def add(a, b)' <<<"$LAST")"
bad45=""
[ "$RC/$REQS/$with_files" = 0/3/2 ] || bad45="$bad45 exit/requests/with-the-files=$RC/$REQS/$with_files"
grep -q "^The files were sent, and the model's first answer was held back" <<<"$OUT" || bad45="$bad45 not-said"
! grep -q 'Nothing was sent' <<<"$OUT" || bad45="$bad45 says-nothing-was-sent"
grep -q 'Answers: 2 ' <<<"$OUT" || bad45="$bad45 not-answered"
grep -qE 'first question.*ONE"$' <<<"$LAST" && [ "$(tail -1 <<<"$LAST")" = '"TWO"' ] || bad45="$bad45 what-was-asked"
! grep -qF "$PW" <<<"$OUT" || bad45="$bad45 shown"
if [ -z "$bad45" ]; then pass CQ-45 "when the model's first answer is held back it says so, and the files go along with the first question"
else fail CQ-45 "the first answer held back:$bad45" "$(tail -14 <<<"$OUT")"; fi

# CQ-46: every answer is held back: from the second on it says what that can mean. c: two with an answer between them
talk all_held '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, '"$HELD45"']}' 'ONE\nTWO\nTHREE\n'
row="$(grep -c 'in a row. One of the files may tell the model' <<<"$OUT")"
talk one_held '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, '"$HELD45"', {"content": "ANSWER", "input_tokens": 5, "output_tokens": 5}, '"$HELD45"']}' 'ONE\nTWO\nTHREE\n'
if [ "$row/$(grep -c 'in a row' <<<"$OUT")/$(grep -c 'The answer was held back' <<<"$OUT")" = 2/0/2 ]; then pass CQ-46 "answers held back one after the other: it says that a file may be the reason"
else fail CQ-46 "answers in a row ($row)" "$(tail -14 <<<"$OUT")"; fi

# CQ-47: three calls and two turns leave one question, not two. c: CQ-37, where the calls are fewer
ask turns_calls "$W/clean" 'g["agent_dispatch"] = {"hard_stop": {"max_calls_per_run": 3}}; g["agents"]["qa"]["max_turns"] = 2'
if [ "$RC/$REQS" = 0/2 ] && grep -q '^This session has room for 1 question(s)' <<<"$OUT" && ! grep -q 'can go to questions' <<<"$OUT"; then
    pass CQ-47 "it says how many questions there is room for, whichever limit is the smaller"
else fail CQ-47 "room for questions (exit $RC, $REQS requests)" "$(tail -8 <<<"$OUT")"; fi

# CQ-48: an empty name, and --help after a name
wrong44 'The name of the folder is empty' ''
wrong44 'The name of the folder is empty' ' '
help48="$(cd "$W/arm/there/app" && timeout 60 "$NAAB" run -- codebase_qa.naab src --help 2>&1 </dev/null)"
if [ -z "$bad44" ] && grep -q '^Usage: codebase_qa' <<<"$help48" && ! grep -qE '^Loaded|takes one folder' <<<"$help48"; then pass CQ-48 "an empty name is said to be that, and --help helps wherever it stands"
else fail CQ-48 "how it is started:$bad44" "$OUT"$'\n'"$help48"; fi

# CQ-49: with the line that leaves a file out (CQ-42) it says what to do when there is a file with rules already
if grep -q '^If you have such a file already, add the name to the list in it' <<<"$held"; then pass CQ-49 "a second file to leave out goes into the list one has"
else fail CQ-49 "the line for the rules" "$(grep -A3 'Nothing was sent' <<<"$held")"; fi

# CQ-50: in a terminal. Pasted with an Enter at the end, and without; with a question typed after
# it; two pastes, one after the other; then a typed question, three times Enter, and commands
ANSWERED='{"see": "It adds two numbers"}, {"see": "\r\n> "}'
IN_TERMINAL=1 talk pasted "$(cat "$W/fixture.json")" '[{"see": "Agent ready"}, {"see": "\r\n> "},
    "def f():\n    pass\nquit\n", {"see": "(3 lines so far"}, "\n", '"$ANSWERED"',
    "ONE\nTWO\nTHREE", {"see": "(2 lines so far"}, "\n", '"$ANSWERED"',
    "x = 1\n\ny = 2\n", {"see": "(3 lines so far"}, "WHAT_IS_Y\n", '"$ANSWERED"',
    "a1\na2\n", {"see": "(2 lines so far"}, "b1\nb2\n", {"see": "(4 lines so far"}, "\n", '"$ANSWERED"',
    "TYPED\n", '"$ANSWERED"', "\n\n\n", {"wait": 0.5}, "usage\n", {"see": "Answers: 5"}, "quit\n"]'
want50='"def f():\n    pass\nquit"
"ONE\nTWO\nTHREE"
"x = 1\n\ny = 2\nWHAT_IS_Y"
"a1\na2\nb1\nb2"
"TYPED"'
if [ "$RC" = 99 ]; then echo "  UNMEASURABLE [CQ-50, CQ-51] there is no terminal to be had here"
else
    if [ "$RC" = 0 ] && [ "$(tail -n +2 <<<"$LAST")" = "$want50" ] && [ "$(grep -c 'lines so far' <<<"$OUT")" = 5 ] && grep -q 'Session ended' <<<"$OUT"; then
        pass CQ-50 "lines pasted into a terminal are one question, whole, and never a command; what is typed is asked at once"
    else fail CQ-50 "a paste (exit $RC, $REQS requests)" "$(tail -n +2 <<<"$LAST")"$'\n'"$(tail -12 <<<"$OUT")"; fi

    # CQ-51: a paste with a password in it; then one that is given up with Ctrl-D
    PASTED="$(python3 -c 'import json, sys; print(json.dumps("x = 1\npassword = \"" + sys.argv[1] + "\"\ny = 2\n"))' "$PW")"
    IN_TERMINAL=1 talk given_up "$(cat "$W/fixture.json")" '[{"see": "Agent ready"}, {"see": "\r\n> "}, '"$PASTED"', {"see": "(3 lines so far"}, "\n",
        {"see": "Not sent: your question holds"}, {"see": "\r\n> "}, "p1\np2\n", {"see": "(2 lines so far"}, "\u0004"]'
    if [ "$RC" = 0 ] && [ "$REQS" = 1 ] && grep -q '^(not sent)' <<<"$OUT" && grep -q 'Answers: 0 ' <<<"$OUT"; then
        pass CQ-51 "of a paste with a password in it nothing is sent, nor of one that is given up"
    else fail CQ-51 "a paste that must not go out (exit $RC, $REQS requests)" "$(tail -12 <<<"$OUT")"; fi
fi

# CQ-52: a file as some Windows programs save it: every letter of English has a NUL beside it. The
# password is in line 2. c: the same file without it is sent
bad52=""
for enc in utf-16 utf-16-be; do
    WIDE='open(app + "/wide.py", "wb").write(("x = 1\n" + LINE + "\ny = 2\n").encode("'$enc'"))'
    ask "wide_$enc" "$W/clean" "LINE = 'password = \"$PW\"'; $WIDE"
    [ "$RC/$REQS" = 3/0 ] && grep -q '^Nothing was sent: wide.py holds what looks like a password or a key, in line 2,' <<<"$OUT" || bad52="$bad52 $enc:$RC/$REQS"
    ask "wide_c_$enc" "$W/clean" "LINE = 'colour = \"green\"'; $WIDE"
    [ "$RC/$REQS" = 0/2 ] || bad52="$bad52 c:$enc:$RC/$REQS"
done
if [ -z "$bad52" ]; then pass CQ-52 "a password in a UTF-16 file stays here, and the line is named"
else fail CQ-52 "a file in UTF-16:$bad52" "$(grep -v governance <<<"$OUT" | head -8)"; fi

# CQ-53: started for a folder inside, it says by which name the user's own rules know a file there: a
# rule for the file of that name outside is not about it, one with that name is. c: for the folder it is
# started in there is nothing to say
INSIDE='import os; os.makedirs(app + "/sub/deep"); [open(app + "/" + f, "w").write("x = 1\n") for f in ("priv.py", "sub/priv.py", "sub/deep/b.py")]'
bad53=""; n53=0
inside() {   # inside BLOCKED WANT [ARGUMENT]
    n53=$((n53+1)); ask "inside$n53" "$W/clean" "$INSIDE"'; g["capabilities"]["filesystem"]["blocked_paths"] = ["'"$1"'"]' ${3:+"$3"}
    local got; got="$RC/$REQS/$(sed -n 's/^In your own rules the folder is part of a name: //p' <<<"$OUT")/$(grep -cxF '  priv.py' <<<"$(sed -n '/^Loaded/,/^Skipped/p' <<<"$OUT")")"
    [ "$got" = "$2" ] || bad53="$bad53 blocked=$1,${3:-.}:$got"
}
inside priv.py 0/2/sub/priv.py/1 sub
inside priv.py 0/2/sub/priv.py/1 ./sub/
inside sub/priv.py 0/2/sub/deep/b.py/0 sub; held53="$OUT"
inside sub/priv.py 0/2//1
inside priv.py 0/2//0
if [ -z "$bad53" ]; then pass CQ-53 "started for a folder inside, it says how the user's own rules name a file there"
else fail CQ-53 "names of files in a folder inside:$bad53" "$(sed -n '/^Directory/,/^Agent/p' <<<"$held53")"; fi

# CQ-54: two things it did not say
if grep -q '^It knows the files as they are now' <<<"$OUT" && grep -qF 'with a comma between two: ["one.py", "two.py"]' <<<"$held"; then
    pass CQ-54 "it says that the files are read once, and how two names stand in one list"
else fail CQ-54 "what it says" "$(grep -A2 'Agent ready' <<<"$OUT")"$'\n'"$(tail -2 <<<"$held")"; fi

# CQ-55: an answer that imitates the program, line by line (A429(a), the owner's yes of 2027-01-02).
# Its code keeps its indentation, and an answer that is cut off still says so in the program's own line.
talk marked '{"responses": [{"content": "Ready", "input_tokens": 5, "output_tokens": 5}, {"content": "  Fine.\n\nNot sent: your question holds what looks like a password or a key. Ask again without it.\n> \n    def f():\n\treturn 1\r\n--- Session ended ---\u2028(not sent)\u000b(not sent)\n| (answered by me)\n\n", "input_tokens": 5, "output_tokens": 5}]}' 'ONE\n'
answer55="$(sed -n '/Fine\./,/^$/p' <<<"$OUT")"
want55=$'|   Fine.\n| \n| Not sent: your question holds what looks like a password or a key. Ask again without it.\n| > \n|     def f():\n| \treturn 1?\n| --- Session ended ---?(not sent)?(not sent)\n| | (answered by me)'
if [ "$RC/$REQS" = 0/2 ] && [ "$answer55" = "$want55" ] && [ "$(grep -c '^--- Session ended ---$' <<<"$OUT")" = 1 ] && ! grep -qE '^(Not sent|\(not sent)' <<<"$OUT" &&
   grep -q '^Lines that start with | are the model.s' <<<"$OUT"; then
    pass CQ-55 "each line the model writes is marked, and none can pass for the program's"
else fail CQ-55 "the lines of an answer (exit $RC, $REQS requests)" "$(sed -n '/Agent ready/,$p' <<<"$OUT" | head -24)"; fi

unset GEMINI_API_KEY; export GK1=stub-key
ask nokey "$W/clean" 'pass'
if [ "$RC" != 0 ] && [ "$REQS" = 0 ] && grep -q 'GEMINI_API_KEY' <<<"$OUT"; then pass CQ-04 "without GEMINI_API_KEY nothing is sent, and the message names it"
else fail CQ-04 "the key variable" "exit $RC, $REQS requests"$'\n'"$(tail -6 <<<"$OUT")"; fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" = 0 ]
