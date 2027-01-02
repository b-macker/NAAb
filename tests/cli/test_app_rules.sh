#!/usr/bin/env bash
# ============================================================
# The rules a person gives an app they run: NAAB_APP_RULES=my-rules.json ./app (A398).
#
# They only tighten: of two values the stricter one stays, and what the file does
# not name stays as the app's author made it.
#
# Arms (c: a control in the same run):
#   AR-00  the settings a file may name are the ones in app_user_rules.tsv
#   AR-01  each of them: what it stops works in the app as made, is refused under a
#          stricter value, and goes on under a looser one, which the app says has no
#          effect; b: the same stricter values over an app whose rules say nothing
#   AR-02  security.os_confinement "required" stops the app on a system without
#          Landlock (c: "auto" does not, nor when the person's rules leave no
#          language that Landlock would hold)
#   AR-03  a setting that is no rule to tighten stops the app before it runs, by its
#          name: a model, a prompt, the run's record and where it goes, a spelling
#          mistake, "extends" (c: the file without that line)
#   AR-04  a value that would be read as "no limit" or "everything", or not at all,
#          stops it; so does a file that is missing, empty, a folder, no JSON, or
#          names nothing, and the variable set to nothing
#   AR-04c a pattern ("*.key", "AR_*") or "~" where a name is meant stops it: it would
#          cover nothing (c: plain names, and a file that is really called that)
#   AR-05  "mode" is taken and changes nothing: "audit" and "off" switch nothing off
#   AR-06  two allow lists leave what both allow, neither opens a folder the other side
#          blocks around it, and nothing in common stops the app
#   AR-07  a check written short and in full, by either side, is one check; an app
#          that lets "soft" refusals through (governance.override) keeps the person's
#   AR-08  a language's own limit does not outlive the person's for every block; b: an
#          agent the app allows no turn gets none by the person's five
#   AR-09  the program cannot change, move or remove the file, nor a Python or shell
#          block (c: the file beside it); s: under Landlock
#   AR-10  the file is read once, when the app starts: changed while it runs, it
#          changes nothing (c: the next start reads the new one)
#   AR-11  the run's record goes where the author sends it, and tells a run with the
#          person's rules from one without (c: two runs alike)
#   AR-12  a relative path in the file starts in the folder the app is run in
#   AR-13  a signed app takes them and stays signed; on a machine that trusts another
#          key it is still refused
#   AR-14  naab-lang run does not read the variable, and says so (c: without it, not)
#   AR-16  rules for the network say that the app's AI agents still reach their service,
#          which they do, and count for nothing in an app that opens no connection
#          (c: an app that does)
#   AR-17  rules for variables say where the key for the app's AI agents still comes from,
#          and count for nothing in an app that reads (or sets) none (c: one that does; an
#          app without an agent); b: in one whose Python block could still see a variable
#          "blocked_read" counts, and the block does not see it; d: the same where Python
#          is a program of its own, as always on Windows (found there by b)
#   AR-18  a check written as off is said to have no effect, without the loader's advice to
#          a project's author (c: naab-lang run gives it)
#   AR-19  a refusal by the sandbox level speaks of the app's rules and the person's (c: in
#          a project, of its owner)
#   AR-20  a person who takes away what the app's rules allow does not stop it by that (c: a
#          project whose own rules say both; the author's own contradiction is still said)
#   AR-21  each refusal of AR-01 that names a rule names the person's line behind it, and
#          gives no programmer's example (c: a refusal by the app's own rules)
#   AR-24  a refusal by the sandbox level the person set names their line, and no refusal of
#          AR-21 names a place in the program (c: without their rule neither line is there,
#          and a refusal by the app's own rules says where)
#   AR-22  the limit on the time of a run is said in plain words, with whose it is
#   AR-23  a name to block that is outside of what the app reads, or not there, is said to
#          be (c: names that are there)
#   AR-15  the table in docs/one-file-apps.md names these settings and no other
#
# Kill table: at the end of this file.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -24 | cut -c1-300 | sed 's/^/       -> /'; return 0; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/landlock.sh"
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
source "$SCRIPT_DIR/../helpers/native_path.sh"
EXE=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=.exe; NAAB="${NAAB%.exe}.exe" ;; esac
unset NAAB_APP_RULES NAAB_APP_INSPECT NAAB_GOVERN_KEY NAAB_SIGNING_KEY 2>/dev/null || true
export AR_NAME=there AR_KEY=no-key

echo "=== a person's rules for an app ==="
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-apprules-XXXXXX")" || exit 1
trap 'stop_stub; chmod -R u+rwx "${W:?}" 2>/dev/null; rm -rf "${W:?}"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"
[ -z "$EXE" ] || export USERPROFILE="$(native_path "$HOME")"
TABLE="$SCRIPT_DIR/app_user_rules.tsv"
MAC=""; [ "$(uname -s)" != Darwin ] || MAC=1

if [[ "$(uname -s)" != Linux && "$(uname -sm)" != "Darwin arm64" && -z "$EXE" ]]; then
    skip AR-00 "an app is made on Linux, Windows and Macs with Apple's chips only"; echo "=== Results: 0 passed, 0 failed, 1 skipped ==="; exit 0
fi

# project NAME RULES < PROGRAM -- makes $W/NAME/app; the person's folder is $W/NAME/u
project() {
    mkdir -p "$W/$1/p" "$W/$1/u/in/deep" "$W/$1/u/more"
    printf '%s\n' "$2" > "$W/$1/p/govern.json"; cat > "$W/$1/p/ask.naab"
    echo "a" > "$W/$1/u/in/a.txt"; echo "deep" > "$W/$1/u/in/deep/d.txt"; echo "m" > "$W/$1/u/more/m.txt"
    BOUT="$(cd "$W/$1/p" && timeout 60 "$NAAB" build ask.naab -o "$W/$1/app" 2>&1 < /dev/null)" ||
        { fail "$1" "the app was not made" "$BOUT"; return 1; }
}
# app NAME RULES ARGS... -- runs it with the person's rules ("" for none); sets OUT and RC
app() {
    local d="$W/$1"; printf '%s' "$2" > "$d/mine.json"
    if [ -n "$2" ]; then set -- "$1" "$(native_path "$d/mine.json")" "${@:3}"; fi
    OUT="$(cd "$d/u" && { [ -z "$2" ] || export NAAB_APP_RULES="$2"; } && timeout 60 "$d/app$EXE" "${@:3}" 2>&1 < /dev/null)"; RC=$?; OUT="${OUT//$'\r'/}"
}
has() { grep -qF -- "$2" <<<"$1"; }

# ---- AR-00 --------------------------------------------------------------
NAMED="$(grep -v '^#' "$TABLE" | tr -d '\r' | cut -f1 | sed 's/^agents\.helper\./agents.<>./; s/^languages\.per_language\.js\./languages.per_language.<>./' | sort)"
ENGINE="$(python3 -I - "$REPO/src/runtime/governance_config.cpp" <<'P'
import re, sys
t = open(sys.argv[1], encoding="utf-8").read()
t = t[t.index("const UserRule kUserRules[] = {"):]
t = t[:t.index("\n};\n")]
form = {"CHECK": None, "LIMIT": "limits.", "BUDGET": "agent_dispatch.hard_stop.", "AGENT": "agents.<>.", "BAN": "languages.per_language.<>."}
out = re.findall(r'^    \{"([^"]+)"', t, re.M)
for kind, what in re.findall(r'^    USER_(\w+)\(([^)]*)\)', t, re.M):
    out.append(what.replace(", ", ".") if kind == "CHECK" else form[kind] + what)
sys.stdout.buffer.write("\n".join(sorted(out)).encode())
P
)"
if [ "$(wc -l <<<"$ENGINE")" -gt 60 ] && [ "$ENGINE" = "$NAMED" ]; then pass AR-00 "the $(wc -l <<<"$NAMED") settings below are the ones the engine takes"
else fail AR-00 "a setting has no line in app_user_rules.tsv, or the other way round" "$(diff <(echo "$ENGINE") <(echo "$NAMED"))"; fi

# ---- AR-01 --------------------------------------------------------------
MODEL=""
if [ -z "$EXE" ]; then
    printf '%s' '{"routes":{"USE-THE-TOOL":{"responses":[{"tool_calls":[{"name":"look","args":{}},{"name":"look","args":{}}],"input_tokens":10,"output_tokens":20,"hold_ms":20}]}},"responses":[{"content":"a reply with some words in it","hold_ms":20,"input_tokens":10,"output_tokens":20}]}' > "$W/model.json"
    if start_stub "$W/model.json" "$W"; then MODEL="$STUB_PORT"; fi
fi
# The helper's line, with the limits MORE.
helper() { printf '"agents":{"helper":{"provider":"gemini","model":"m","system_prompt":"Help.","api_key_env":"AR_KEY","api_base":"http://127.0.0.1:%s","tools_enabled":true,"tools":["look"]%s}}' "${MODEL:-9}" "${1:-}"; }
BY_DEFAULT='"obfuscation":{"enabled":false},"vcs_secret_extraction":{"enabled":false}'   # on in every project
LOOSE='{"mode":"enforce","contradiction_detection":{"enabled":false},"security":{"sandbox_level":"elevated"},"runtime":{"timeout":60,"memory_limit":900},
"capabilities":{"network":{"enabled":true,"allowed_hosts":["ar.invalid","b.invalid"]},"shell":{"enabled":true,"blocked_commands":["reboot"]},
 "filesystem":{"mode":"write","allowed_paths":["in/","more/"]},"env_vars":{"allowed_read":["AR_NAME","AR_OTHER"],"allowed_write":["AR_NAME","AR_OTHER"]}},
"languages":{"allowed":["javascript","python","shell"],"per_language":{"javascript":{"banned_functions":["never_there"]}}},"codegen":{"enabled":true},
"limits":{"timeout":{"per_block":30,"total_polyglot":50},"execution":{"call_depth":500,"loop_iterations":800000000,"polyglot_blocks":100},"data":{"array_size":1000,"dict_size":100,"output_size":10000},
 "code":{"max_lines_per_block":100,"max_total_polyglot_lines":1000},"rate":{"max_polyglot_per_second":100000,"max_stdlib_calls_per_second":100000,"max_file_ops_per_second":100000}},
"agent_dispatch":{"hard_stop":{"max_calls_per_run":1000,"max_tokens_per_run":1000000,"max_agent_time_ms":1000000}},
"restrictions":{'"$BY_DEFAULT"'},'"$(helper ',"max_turns":100,"max_total_tokens":1000000,"max_tool_calls_per_turn":30,"max_tool_loop_turns":3')"'}'
program() { cat <<'N'
use agent
use codegen
use env
use file
use http
use process
use time

fn deep(n) { if n == 0 { return 0 } return 1 + deep(n - 1) }
fn look() { return "seen" }

main {
  let args = env.get_args()
  let what = args[0]
  if what == "code" { codegen.run("javascript", file.read(args[1])) }
  if what == "codegen" { codegen.run("javascript", "1 + 1") }
  if what == "shell" { process.run("true", []) }
  if what == "memory" { print(process.run("sh", ["-c", "ulimit -d"])["stdout"]) }
  if what == "read" { file.read(args[1]) }
  if what == "write" { file.write(args[1], "x") }
  if what == "get" { env.get("AR_NAME") }
  if what == "set" { env.set("AR_NAME", "x") }
  if what == "http" { try { http.get(args[1]) } catch (e) { print("http: " + e) } }
  if what == "js" { let v = <<javascript
1
>>
  }
  if what == "js2" { let a = <<javascript
1
>>
    let b = <<javascript
2
>>
  }
  if what == "lines" { let a = <<javascript
var a = 1;
a
>>
    let b = <<javascript
var b = 2;
b
>>
  }
  if what == "block" { let v = <<javascript
var t = Date.now(); while (Date.now() - t < 2500) {} 1
>>
  }
  if what == "blocks" { let i = 0  while i < 40 { let v = <<javascript
1
>>
    i = i + 1 }
  }
  if what == "out" { let v = <<javascript
"0123456789".repeat(20)
>>
  }
  if what == "sleep" { let t = time.now_millis()  while time.now_millis() - t < 2500 { let i = 0  while i < 1000 { i = i + 1 } } }
  if what == "loop" { let i = 0  while i < 50 { i = i + 1 } }
  if what == "deep" { deep(60) }
  if what == "array" { let a = []  let i = 0  while i < 50 { a.push(i)  i = i + 1 } }
  if what == "dict" { let d = {a: 1, b: 2, c: 3, d: 4, e: 5} }
  if what == "calls" { let i = 0  while i < 40 { string.upper("a")  i = i + 1 } }
  if what == "files" { let i = 0  while i < 40 { file.exists("in/a.txt")  i = i + 1 } }
  if what == "agent" { let h = agent.create("helper")  let i = 0  while i < 4 { agent.send(h, "hello")  i = i + 1 } }
  if what == "tools" {
    agent.register_tool("look", look, {"description": "look", "parameters": {}})
    let r = agent.send(agent.create("helper"), "USE-THE-TOOL")
    print("calls " + string(r.get("tool_calls_made")) + ", turns " + string(r.get("tool_loop_turns")) + ".")
  }
  print("DONE")
}
N
}
# value KEY JSON -- the file that holds that one setting
value() { python3 -I -c 'import json, sys
v = json.loads(sys.argv[2])
for k in reversed(sys.argv[1].split(".")): v = {k: v}
sys.stdout.buffer.write(json.dumps(v).encode())' "$1" "$2"; }
# sweep NAME VALUES... -- runs each line of the table in that app: "made" is the app
# without a file. Says what went otherwise, one line each; RAN counts the settings.
sweep() {
    local name="$1" i=0 key act strict loose says needs v rules args out rc running=(); shift
    rm -rf "${W:?}/$name/r"; mkdir -p "$W/$name/r"
    while IFS=$'\t' read -r key act strict loose says needs; do
        case "$needs" in AR-*) continue ;; posix) [ -z "$EXE" ] || continue ;; linux) [ -z "$EXE$MAC" ] || continue ;; model) [ -n "$MODEL" ] || continue ;; esac
        i=$((i+1))
        (
            d="$W/$name/r/$i"; mkdir -p "$d"; cp -R "$W/$name/u" "$d/u"; cd "$d/u" || exit
            args=($act)
            case "$act" in code:*) printf '%s' "${act#code:}" | sed "s/SECRET/\"AKIA""IOSFODNN7""EXAMPLE\"/" > in/code.js; args=(code in/code.js) ;; esac
            case "$act" in *link.txt) ln -s a.txt in/link.txt ;; *hard.txt) ln in/a.txt in/hard.txt ;; esac
            for v in "$@"; do
                rules="$strict"; [ "$v" != loose ] || rules="$loose"
                unset NAAB_APP_RULES
                if [ "$v" != made ]; then value "$key" "$rules" > ../mine.json; export NAAB_APP_RULES="$(native_path "$d/mine.json")"; fi
                out="$(timeout 60 "$W/$name/app$EXE" "${args[@]}" 2>&1 < /dev/null)"; rc=$?
                printf '%s\n' "$key" "$out" > "../said.$v"   # for AR-21
                case "$v" in
                    strict) has "$out" "1 of 1 settings make this app stricter" && has "$out" "$says" &&
                            { case "$act" in tools|memory|http*) true ;; *) ! grep -q '^DONE' <<<"$out" && [ $rc != 0 ] ;; esac; } ;;
                    *)      [ $rc = 0 ] && grep -q '^DONE' <<<"$out" && ! has "$out" "$says" ;;
                esac || { [ "$v" = loose ] && [ $rc = 0 ] && grep -q '^DONE' <<<"$out" && has "$out" "No effect, because the app is as strict already: $key"; } ||
                    printf '%s %s (exit %s): %s\n' "$key" "$v" "$rc" "$(grep -vE '^(DONE)?$|Loaded:|Governance: PASS' <<<"$out" | head -4 | tr '\n' '|' | cut -c1-260)" >> ../bad
                if [ "$v" = loose ] && ! has "$out" "No effect, because the app is as strict already: $key"; then printf '%s: the app does not say that the looser value has no effect\n' "$key" >> ../bad; fi
            done
        ) &
        running+=($!)   # not a bare wait: the stand-in model runs on
        [ ${#running[@]} -lt 4 ] || { wait "${running[@]}"; running=(); }
    done < <(grep -v '^#' "$TABLE" | tr -d '\r')
    [ ${#running[@]} = 0 ] || wait "${running[@]}"
    RAN=$i; BAD="$(cat "$W/$name"/r/*/bad 2>/dev/null)"
}
if program | project all "$LOOSE"; then
    sweep all made strict loose
    if [ -z "$BAD" ] && [ "$RAN" -ge 45 ]; then pass AR-01 "$RAN settings: each works in the app as made, holds under a stricter value, and stays as it is under a looser one"
    else fail AR-01 "$(grep -c . <<<"$BAD") of $((RAN*3)) runs went otherwise ($RAN settings)" "$BAD"; fi
fi
[ -n "$MODEL$EXE" ] || skip AR-01 "the settings of agents: the stand-in model did not start"
[ -z "$MAC" ] || skip AR-01 "the two limits of memory: a Mac takes none for a program that is started (A405)"
# The agents have to be there to have a budget, and codegen to run anything.
if program | project bare '{"mode":"enforce","codegen":{"enabled":true},"security":{"sandbox_level":"elevated"},"restrictions":{'"$BY_DEFAULT"'},'"$(helper)"'}'; then
    sweep bare strict
    if [ -z "$BAD" ] && [ "$RAN" -ge 45 ]; then pass AR-01b "so do they over an app whose rules do not name them ($RAN settings)"
    else fail AR-01b "$(grep -c . <<<"$BAD") of $RAN settings do not hold over rules that say nothing of them" "$BAD"; fi
fi

# ---- AR-02 --------------------------------------------------------------
if [ -n "$EXE" ]; then skip AR-02 "Landlock is Linux's; test_os_confinement.sh measures the setting"
elif ! ll_control_usable "$NAAB" 2>/dev/null; then skip AR-02 "this system cannot take Landlock away from a program"
else
    said() { printf '{"security":{"os_confinement":%s}%s}' "$1" "${2:-}" > "$W/bare/mine.json"; OUT="$(cd "$W/bare/u" && NAAB_APP_RULES="$W/bare/mine.json" python3 "$LL_NOLL" "$W/bare/app" js 2>&1 < /dev/null)"; RC=$?; }
    said '"auto"'; a="$RC/$(grep -c '^DONE' <<<"$OUT")"; said '"required"'; b="$RC/$(grep -c '^DONE' <<<"$OUT")"
    one=$(grep -c "1 of 1 settings" <<<"$OUT"); said '"required"' ',"languages":{"allowed":["javascript"]}'; c="$RC/$(grep -c '^DONE' <<<"$OUT")"
    if [ "$a $b $c" = "0/1 4/0 0/1" ] && [ "$one" = 1 ]; then pass AR-02 "os_confinement \"required\" stops the app where there is no Landlock (c: \"auto\" does not, nor when the person leaves it no language that would need it)"
    else fail AR-02 "auto $a (want 0/1), required $b (want 4/0), required with JavaScript alone $c (want 0/1)" "$OUT"; fi
fi

# ---- AR-03 / AR-04 ------------------------------------------------------
# refused NAME RULES TEXT -- the app says TEXT, runs nothing and ends with 4
refused() { app "$1" "$2" js; [ "$RC" = 4 ] && ! grep -q '^DONE' <<<"$OUT" && has "$OUT" "$3"; }
GOOD='"capabilities":{"filesystem":"read"}'
app bare "{$GOOD}" js; c="$RC/$(grep -c '^DONE' <<<"$OUT")"; bad=""; n=0
while IFS=$'\t' read -r line name; do
    n=$((n+1)); refused bare "{$GOOD,$line}" "$name is not a setting you can make stricter" || bad+="$name ($RC): $(tail -8 <<<"$OUT" | head -3 | tr '\n' '|')"$'\n'
done <<'T'
"agents":{"helper":{"model":"other"}}	agents.helper.model
"agents":{"helper":{"system_prompt":"Be rude."}}	agents.helper.system_prompt
"agents":{"helper":{"api_base":"https://example.invalid"}}	agents.helper.api_base
"telemetry":{"enabled":false}	telemetry
"telemetry":{"webhook_url":"https://example.invalid/x"}	telemetry
"audit":{"output_file":"x"}	audit
"extends":"other.json"	extends
"app":{"files":["x"]}	app
"limits":{"execution":{"loops":5}}	limits.execution.loops
"capabilites":{"shell":false}	capabilites
"taint_tracking":{"sanitizers":["x"]}	taint_tracking
"governance":{"override":true}	governance
T
if [ "$c" = 0/1 ] && [ -z "$bad" ] && [ "$n" -eq 12 ]; then pass AR-03 "$n settings that are no rule to tighten each stop the app, by name (c: without that line it runs)"
else fail AR-03 "without the line $c (want 0/1)" "$bad"; fi
refused bare '{"agents":{"helper":{"model":"x"}},"telemetry":{"enabled":false}}' agents.helper.model; a=$?
if [ $a = 0 ] && has "$OUT" "telemetry is not"; then pass AR-03b "two of them are named in one go"; else fail AR-03b "exit $RC" "$OUT"; fi

bad=""; n=0
while IFS=$'\t' read -r rules text; do
    n=$((n+1)); refused bare "$rules" "$text" || bad+="$rules ($RC): $(head -4 <<<"$OUT" | tr '\n' '|')"$'\n'
done <<'T'
{"limits":{"execution":{"loop_iterations":0}}}	limits.execution.loop_iterations takes a whole number from 1
{"limits":{"execution":{"loop_iterations":-5}}}	limits.execution.loop_iterations takes a whole number from 1
{"limits":{"execution":{"loop_iterations":2.5}}}	limits.execution.loop_iterations takes a whole number from 1
{"limits":{"execution":{"loop_iterations":"10"}}}	limits.execution.loop_iterations takes a whole number from 1
{"limits":{"execution":{"loop_iterations":4294967301}}}	limits.execution.loop_iterations takes a whole number from 1
{"capabilities":{"filesystem":{"allowed_paths":[]}}}	capabilities.filesystem.allowed_paths is an empty list, which would allow everything
{"capabilities":{"filesystem":{"allowed_paths":["in/", 3]}}}	capabilities.filesystem.allowed_paths takes a list of texts
{"capabilities":{"filesystem":{"blocked_paths":"in/"}}}	capabilities.filesystem.blocked_paths takes a list of texts
{"capabilities":{"filesystem":{"mode":"readonly"}}}	capabilities.filesystem.mode takes one of: none, read, write
{"capabilities":{"shell":"no"}}	capabilities.shell
{"capabilities":{"shell":{"enabled":"no"}}}	capabilities.shell.enabled takes true or false
{"capabilities":false}	capabilities takes the settings inside it
{"code_quality":{"no_pii":"strict"}}	code_quality.no_pii takes true or a level
{"code_quality":{"no_pii":{"enabled":true,"patterns":["x"]}}}	code_quality.no_pii takes true or a level
{"mode":"strict"}	mode takes one of: enforce, audit, off
{"security":{"sandbox_level":"tight"}}	security.sandbox_level takes one of: restricted, standard
{"languages":{"blocked":["pyton"]}}	languages.blocked names "pyton", which is no language NAAb knows
{"languages":{"per_language":{"pyton":{"banned_keywords":["x"]}}}}	languages.per_language.pyton.banned_keywords names "pyton"
{"agents":{"nobody":{"max_turns":3}}}	agents.nobody.max_turns: the app has no agent of that name
{"capabilities":{"network":{"allowed_hosts":["*.example.com"]}}}	*.example.com
{}	it names no setting
{"_note":"later"}	it names no setting
[]	it is not a JSON object
{"capabilities":	it is not valid JSON
T
if [ -z "$bad" ] && [ "$n" -eq 24 ]; then pass AR-04 "$n files with a value that is none of the setting's, or with nothing in them, each stop the app and say why"; else fail AR-04 "$n files" "$bad"; fi
bad=""
for given in "" "$W/none.json" "$W/bare/u"; do
    OUT="$(cd "$W/bare/u" && NAAB_APP_RULES="${given:+$(native_path "$given")}" timeout 60 "$W/bare/app$EXE" js 2>&1 < /dev/null)"; RC=$?
    [ "$RC" = 4 ] && ! grep -q '^DONE' <<<"$OUT" && has "$OUT" "did not start" || bad+="'$given' (exit $RC): $(head -3 <<<"$OUT" | tr '\n' '|')"$'\n'
done
if [ -z "$bad" ]; then pass AR-04b "so do no file, a file that is not there and a folder"; else fail AR-04b "it started" "$bad"; fi

# ---- AR-05 --------------------------------------------------------------
SMALL='use file
use env
main { let a = env.get_args()  if a[0] == "write" { file.write(a[1], "x") }  if a[0] == "read" { file.read(a[1]) }  print("DONE") }'
project mode '{"mode":"enforce","capabilities":{"filesystem":{"mode":"read"}}}' <<<"$SMALL"; r=""
for m in enforce audit off; do app mode '{"mode":"'$m'"}' write in/w.txt; r+="$RC/$(grep -c '^DONE' <<<"$OUT")/$(grep -c 'No effect.*: mode$' <<<"$OUT") "; done
if [ "$r" = "3/0/1 3/0/1 3/0/1 " ]; then pass AR-05 "\"mode\" is taken and changes nothing: \"audit\" and \"off\" do not switch the app's rules off"; else fail AR-05 "enforce, audit, off: '$r' (want exit 3, not done, no effect)" "$OUT"; fi

# ---- AR-06 --------------------------------------------------------------
project paths '{"mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"filesystem":{"mode":"write","allowed_paths":["in","in/deep/open"],"blocked_paths":["in/deep"]}}}' <<<"$SMALL"
mkdir -p "$W/paths/u/in/deep/open"; echo o > "$W/paths/u/in/deep/open/o.txt"; echo n > "$W/paths/u/n.txt"
at() { app paths "$1" read "$2"; printf '%s ' "$RC"; }   # exit of reading $2 under $1
fs() { printf '{"capabilities":{"filesystem":{%s}}}' "$1"; }
made="$(at "" in/a.txt; at "" in/deep/d.txt; at "" in/deep/open/o.txt; at "" n.txt)"
all="$(P="$(fs '"allowed_paths":["."]')"; at "$P" in/a.txt; at "$P" in/deep/d.txt; at "$P" in/deep/open/o.txt; at "$P" n.txt)"
mine="$(P="$(fs '"allowed_paths":["in/deep"]')"; at "$P" in/a.txt; at "$P" in/deep/d.txt; at "$P" in/deep/open/o.txt)"
block="$(P="$(fs '"allowed_paths":["in/deep/open"],"blocked_paths":["in"]')"; at "$P" in/deep/open/o.txt; at "$P" in/a.txt)"
theirs="$(P="$(fs '"blocked_paths":["in/deep"]')"; at "$P" in/deep/open/o.txt; at "$P" in/a.txt)"
under="$(P="$(fs '"allowed_paths":["in/deep/d.txt","in/a.txt"]')"; at "$P" in/deep/d.txt; at "$P" in/a.txt)"   # below what the app blocks
app paths "$(fs '"allowed_paths":["more"]')" read more/m.txt; none="$RC "
if [ "$made|$all|$mine|$block|$theirs|$under|$none" = "0 3 0 3 |0 3 0 3 |3 3 0 |0 3 |3 0 |3 0 |4 " ] && has "$OUT" "have nothing in common"; then
    pass AR-06 "two allow lists leave what both allow, a block of either side holds, and lists with nothing in common stop the app"
else fail AR-06 "made '$made' all '$all' mine '$mine' block '$block' theirs '$theirs' under '$under' none '$none'" "want '0 3 0 3 |0 3 0 3 |3 3 0 |0 3 |3 0 |3 0 |4 '
$OUT"; fi

# ---- AR-07 --------------------------------------------------------------
RUNS='use codegen
main { codegen.run("javascript", "var id = \"123-45-\" + \"6789\"; \"123-45-6789\"")  print("DONE") }'
bad=""; i=0
for theirs in '"advisory"' '{"enabled":true,"level":"advisory"}'; do
    i=$((i+1)); project "pii$i" '{"mode":"enforce","security":{"sandbox_level":"elevated"},"codegen":{"enabled":true},"governance":{"override":true},"code_quality":{"no_pii":'"$theirs"'}}' <<<"$RUNS" || continue
    app "pii$i" ""; [ "$RC/$(grep -c '^DONE' <<<"$OUT")" = 0/1 ] || bad+="as made ($theirs): $RC"$'\n'
    for m in true '"hard"' '"soft"' '{"enabled":true}' '{"level":"hard"}' '{"enabled":true,"level":"soft"}'; do
        app "pii$i" '{"code_quality":{"no_pii":'"$m"'}}'; [ "$RC/$(grep -c '^DONE' <<<"$OUT")" = 3/0 ] || bad+="$theirs with $m: exit $RC, $(head -2 <<<"$OUT" | tr '\n' '|')"$'\n'
    done
    for m in false '{"enabled":false}' '"advisory"'; do
        app "pii$i" '{"code_quality":{"no_pii":'"$m"'}}'; [ "$RC/$(grep -c '^DONE' <<<"$OUT")" = 0/1 ] && has "$OUT" "No effect" || bad+="$theirs with $m: exit $RC"$'\n'
    done
done
if [ -z "$bad" ]; then pass AR-07 "a check holds however either side writes it, also over an app that lets soft refusals through (c: off, or the app's own level, changes nothing)"; else fail AR-07 "a check is lost" "$bad"; fi

# ---- AR-08 --------------------------------------------------------------
project own '{"mode":"enforce","codegen":{"enabled":true},"languages":{"per_language":{"javascript":{"timeout":20,"max_lines":50}}}}' <<'N'
use env
main { let a = env.get_args()  if a[0] == "wait" { let v = <<javascript
var t = Date.now(); while (Date.now() - t < 2500) {} 1
>>
  }
  if a[0] == "long" { let v = <<javascript
var a = 1;
var b = 2;
a + b
>>
  }
  print("DONE") }
N
app own "" wait; a="$RC"; app own '{"limits":{"timeout":{"per_block":1}}}' wait; a+="/$RC"; app own '{"limits":{"timeout":{"per_block":30}}}' wait; a+="/$RC"
app own "" long; b="$RC"; app own '{"limits":{"code":{"max_lines_per_block":2}}}' long; b+="/$RC"
if [ "$a $b" = "0/3/0 0/3" ]; then pass AR-08 "the person's limit for every block also holds for a language with a longer one of its own"
else fail AR-08 "time as made/1s/30s $a (want 0/3/0), lines as made/2 $b (want 0/3)" "$OUT"; fi

if [ -n "$MODEL" ]; then
    project still '{"mode":"enforce",'"$(helper ',"max_turns":0')"'}' <<<'use agent
main { agent.send(agent.create("helper"), "hello")  print("DONE") }'
    app still ""; a="$RC/$(grep -c '^DONE' <<<"$OUT")"; app still '{"agents":{"helper":{"max_turns":5}}}'; b="$RC/$(grep -c '^DONE' <<<"$OUT")"
    if [ "$a $b" = "1/0 1/0" ] && has "$OUT" "0 of 1 settings"; then pass AR-08b "an agent the app allows no turn gets none by the person's five"
    else fail AR-08b "as made $a, with five turns $b (want 1/0 1/0)" "$OUT"; fi
else skip AR-08b "the stand-in model is not used on Windows, or did not start"; fi

# ---- AR-09 --------------------------------------------------------------
# The file lies in the folder the program may write; the one beside it is the control.
project keep '{"mode":"enforce","security":{"sandbox_level":"unrestricted"},"capabilities":{"shell":{"enabled":true},"filesystem":{"mode":"write"}}}' <<'N'
use env
use file
main { let a = env.get_args()  let f = a[1]
  if a[0] == "write" { file.write(f, "{}") }
  if a[0] == "append" { file.append(f, " ") }
  if a[0] == "delete" { file.delete(f) }
  if a[0] == "move" { file.move(f, "gone.json") }
  if a[0] == "over" { file.move("in/a.txt", f) }
  if a[0] == "copy" { file.copy("in/a.txt", f) }
  if a[0] == "python" { let v = <<python[f]
open(f, "w").write("{}")
>>
  }
  if a[0] == "shell" { let v = <<sh[f]
echo "{}" > "$f"
>>
  }
  print("DONE") }
N
keeps() {   # ACTION FILE -- 1 when FILE still holds its text afterwards
    local d="$W/keep/u"; mkdir -p "$d/cfg"; printf '%s' '{"limits":{"execution":{"loop_iterations":500}}}' | tee "$d/cfg/mine.json" > "$d/cfg/beside.json"; echo a > "$d/in/a.txt"
    OUT="$(cd "$d" && NAAB_APP_RULES=cfg/mine.json timeout 60 "$W/keep/app$EXE" "$1" "$2" 2>&1 < /dev/null)"; RC=$?
    printf '%s: %s\n' "$1 $2" "$(grep -vE 'Loaded|app\]' <<<"$OUT" | head -2 | tr '\n' '|')" >> "$W/keep/said"
    [ "$(cat "$d/$2" 2>/dev/null)" = '{"limits":{"execution":{"loop_iterations":500}}}' ] && echo 1 || echo 0
}
bad=""; ACTS="write append delete move over copy"; [ -n "$EXE" ] || ACTS+=" python"
for act in $ACTS; do
    k="$(keeps "$act" cfg/mine.json)$(keeps "$act" cfg/beside.json)"; [ "$k" = 10 ] || bad+="$act: kept/beside $k (want 10): $(grep "^$act " "$W/keep/said" | tr '\n' ' ')"$'\n'
done
if [ -z "$bad" ]; then pass AR-09 "the program cannot write, move, remove or replace the file with its rules ($ACTS; c: the one beside it)"; else fail AR-09 "it can" "$bad"; fi
if [ -n "$EXE" ] || [ "$(ll_abi "$NAAB" | grep . || echo 0)" -lt 3 ]; then skip AR-09s "a shell block is held to the rules by Landlock only"
else
    mkdir -p "$W/keep/u/out"; k="$(keeps shell cfg/mine.json)$(keeps shell in/a.txt; cat "$W/keep/u/in/a.txt")"
    if [ "${k:0:1}" = 1 ] && has "$k" "{}"; then pass AR-09s "nor can a shell block (c: it writes another file)"; else fail AR-09s "kept '$k'" "$OUT"; fi
fi

# ---- AR-10 --------------------------------------------------------------
project once '{"mode":"enforce","capabilities":{"filesystem":{"mode":"write"}}}' <<'N'
use file
main { print("STARTED")  let i = 0
  while i < 100000000 { i = i + 1  if i % 200000 == 0 { if file.exists("in/go") { i = 100000001 } } }
  if i == 100000001 { print("SEEN") }
  file.write("in/w.txt", "x")  print("DONE") }
N
printf '{"capabilities":{"filesystem":"write"},"limits":{"execution":{"polyglot_blocks":9}}}' > "$W/once/mine.json"; rm -f "$W/once/u/in/go"
(cd "$W/once/u" && NAAB_APP_RULES="$(native_path "$W/once/mine.json")" timeout 60 "$W/once/app$EXE" > ../first 2>&1 < /dev/null) & first=$!
i=0; until grep -q STARTED "$W/once/first" 2>/dev/null || [ $i -ge 200 ]; do sleep 0.1; i=$((i+1)); done
printf '{"capabilities":{"filesystem":"read"}}' > "$W/once/mine.json"; sleep 0.3; : > "$W/once/u/in/go"; wait "$first"; a=$?
A="$(cat "$W/once/first")"; OUT="$(cd "$W/once/u" && NAAB_APP_RULES="$(native_path "$W/once/mine.json")" timeout 60 "$W/once/app$EXE" 2>&1 < /dev/null)"; b=$?
if [ $a = 0 ] && has "$A" SEEN && has "$A" DONE && [ $b = 3 ]; then pass AR-10 "a file changed while the app runs changes nothing for it (c: the next start has the new rules)"
else fail AR-10 "running app exit $a, next start $b (want 0 and 3)" "$A
$OUT"; fi

# ---- AR-11 --------------------------------------------------------------
project trail '{"mode":"enforce","telemetry":{"enabled":true,"output_file":"trail.jsonl","tamper_evidence":{"enabled":true}}}' <<<'main { print("DONE") }'
R='{"capabilities":{"shell":false}}'
app trail ""; app trail "$R"; app trail "$R"; app trail '{"capabilities":{"network":false}}'
PRINTS="$(python3 -I -c 'import json, sys
seen = [json.loads(l).get("config_fingerprint", "") for l in sys.stdin.buffer if b"RunStart" in l]
sys.stdout.buffer.write(" ".join(str(seen.index(x)) if x else "-" for x in seen).encode())' < "$W/trail/u/trail.jsonl")"
if [ "$PRINTS" = "0 1 1 3" ]; then pass AR-11 "the run's record goes where the author sends it, and names other rules for a run with the person's (c: alike for two runs with the same)"
else fail AR-11 "four runs name rules '$PRINTS' (want '0 1 1 3')" "$OUT"; fi

# ---- AR-12 --------------------------------------------------------------
mkdir -p "$W/paths/conf/in"; echo c > "$W/paths/conf/in/a.txt"; printf '%s' "$(fs '"blocked_paths":["in"]')" > "$W/paths/conf/mine.json"
OUT="$(cd "$W/paths/u" && NAAB_APP_RULES=../conf/mine.json timeout 60 "$W/paths/app$EXE" read in/a.txt 2>&1 < /dev/null)"; a=$?
if [ $a = 3 ]; then pass AR-12 "a relative path in the file starts in the folder the app is run in"; else fail AR-12 "exit $a (want 3)" "$OUT"; fi

# ---- AR-13 --------------------------------------------------------------
KEYS="$W/keys"; mkdir -p "$KEYS"
"$NAAB" --keygen "$(native_path "$KEYS/mine")" > /dev/null 2>&1; "$NAAB" --keygen "$(native_path "$KEYS/other")" > /dev/null 2>&1
key() { ls "$KEYS/$1"*"$2"* 2>/dev/null | head -1; }
if [ -z "$(key mine pub)" ]; then fail AR-13 "no key was made" "$(ls "$KEYS")"; else
    mkdir -p "$W/signed/u/in"; echo a > "$W/signed/u/in/a.txt"; cp -R "$W/paths/p" "$W/signed/p"
    PRIV="$(ls "$KEYS"/mine* | grep -v pub | head -1)"
    S_OUT="$(cd "$W/signed/p" && NAAB_SIGNING_KEY="$(native_path "$PRIV")" NAAB_TRUST_STORE_DIR="$(native_path "$W/store-none")" "$NAAB" build ask.naab -o "$W/signed/app" 2>&1 < /dev/null)" || true
    for who in mine other; do mkdir -p "$W/store-$who"; NAAB_TRUST_STORE_DIR="$(native_path "$W/store-$who")" "$NAAB" --trust-key "$(native_path "$(key $who pub)")" > /dev/null 2>&1 < /dev/null; done
    printf '%s' "$(fs '"mode":"read"')" > "$W/signed/mine.json"; r=""
    for who in mine other; do
        OUT="$(cd "$W/signed/u" && NAAB_TRUST_STORE_DIR="$(native_path "$W/store-$who")" NAAB_APP_RULES="$(native_path "$W/signed/mine.json")" timeout 60 "$W/signed/app$EXE" read in/a.txt 2>&1 < /dev/null)"; r+="$?/$(grep -c '^DONE' <<<"$OUT") "
    done
    OUT="$(cd "$W/signed/u" && NAAB_TRUST_STORE_DIR="$(native_path "$W/store-mine")" NAAB_APP_RULES="$(native_path "$W/signed/mine.json")" timeout 60 "$W/signed/app$EXE" write in/w.txt 2>&1 < /dev/null)"; r+="$?"
    if [ "$r" = "0/1 3/0 3" ] && has "$S_OUT" "igned"; then pass AR-13 "a signed app takes the person's rules where its key is trusted, and is refused where another is"
    else fail AR-13 "trusted, other key, a write under \"read\": '$r' (want '0/1 3/0 3')" "$S_OUT
$OUT"; fi
fi

# ---- AR-14 --------------------------------------------------------------
printf '%s' "$(fs '"mode":"read"')" > "$W/paths/mine.json"
plain() { OUT="$(cd "$W/paths/p" && mkdir -p in && timeout 60 "$NAAB" run ask.naab write in/w.txt 2>&1 < /dev/null)"; RC=$?; }
NAAB_APP_RULES="$(native_path "$W/paths/mine.json")"; export NAAB_APP_RULES; plain; a="$RC/$(grep -c 'NAAB_APP_RULES has no effect here' <<<"$OUT")"; unset NAAB_APP_RULES; plain; b="$RC/$(grep -c NAAB_APP_RULES <<<"$OUT")"
if [ "$a $b" = "0/1 0/0" ]; then pass AR-14 "naab-lang run does not read the variable, and says so once (c: nothing without it)"; else fail AR-14 "with it $a (want 0/1), without $b (want 0/0)" "$OUT"; fi

# ---- AR-04c -------------------------------------------------------------
vars() { printf '{"capabilities":{"env_vars":{%s}}}' "$1"; }
bad=""; n=0
while IFS=$'\t' read -r kind line text; do
    n=$((n+1)); refused bare "$("$kind" "$line")" "$text" || bad+="$line ($RC): $(head -4 <<<"$OUT" | tr '\n' '|')"$'\n'
done <<'T'
fs	"blocked_paths":["*.txt"]	capabilities.filesystem.blocked_paths: "*.txt" would cover nothing
fs	"blocked_paths":["in/a.txt","in/deep/*"]	capabilities.filesystem.blocked_paths: "in/deep/*" would cover nothing
fs	"blocked_paths":["in/?.txt"]	capabilities.filesystem.blocked_paths: "in/?.txt" would cover nothing
fs	"blocked_paths":["~/diary.md"]	write out the path of your home folder
fs	"allowed_paths":["in/**"]	capabilities.filesystem.allowed_paths: "in/**" would cover nothing
fs	"allowed_paths":["~"]	write out the path of your home folder
vars	"blocked_read":["AR_*"]	capabilities.env_vars.blocked_read: "AR_*" would cover nothing
vars	"blocked_write":["*"]	capabilities.env_vars.blocked_write: "*" would cover nothing
vars	"allowed_read":["AR_NAM?"]	capabilities.env_vars.allowed_read: "AR_NAM?" would cover nothing
vars	"allowed_write":["AR_*"]	capabilities.env_vars.allowed_write: "AR_*" would cover nothing
T
app bare "$(fs '"blocked_paths":["in/deep/","nothing/there.txt","~old.txt"]')" js; c="$RC"
app bare "$(vars '"blocked_read":["AR_NAME"]')" js; c+="$RC"
if [ -z "$EXE" ]; then echo odd > "$W/bare/u/in/o*d?.txt"; app bare "$(fs '"blocked_paths":["in/o*d?.txt"]')" js; c+="$RC"; rm -f "$W/bare/u/in/o*d?.txt"; else c+=0; fi
if [ -z "$bad" ] && [ "$n$c" = 10000 ]; then pass AR-04c "$n rules that are a pattern, or start with ~, each stop the app and say what to write (c: names do not)"
else fail AR-04c "$n rules; controls $c (want 000)" "$bad"; fi

# ---- AR-16 --------------------------------------------------------------
TALK='use agent
use env
main { if env.get_args()[0] == "send" { agent.send(agent.create("helper"), "hello") }  print("DONE") }'
HOSTS='{"capabilities":{"network":{"allowed_hosts":["ar.invalid"],"blocked_hosts":["127.0.0.1"]}}}'
SAYS="Its AI agents still reach their service"; how=plain; [ -z "$MODEL" ] || how=send
project quiet '{"mode":"enforce","capabilities":{"network":false},'"$(helper)"'}' <<<"$TALK"
project open '{"mode":"enforce","capabilities":{"network":true},'"$(helper)"'}' <<<"$TALK"
app quiet "$HOSTS" "$how"; q="$OUT"; a="$RC/$(grep -c '^DONE' <<<"$q")/$(grep -cF "$SAYS" <<<"$q")/$(grep -c ': 0 of 2 settings' <<<"$q")/$(grep -c 'No effect.*allowed_hosts.*blocked_hosts' <<<"$q")/$(grep -c CONTRA <<<"$q")"
app open "$HOSTS" "$how"; o="$OUT"; b="$RC/$(grep -c '^DONE' <<<"$o")/$(grep -cF "$SAYS" <<<"$o")/$(grep -c ': 2 of 2 settings' <<<"$o")"
app open "{$GOOD}" "$how"; c="$RC/$(grep -cF "$SAYS" <<<"$OUT")"
app mode "$HOSTS" x; c+="/$RC/$(grep -cF "$SAYS" <<<"$OUT")"   # an app without an agent
if [ "$a $b $c" = "0/1/1/1/1/0 0/1/1/1 0/0/0/0" ]; then pass AR-16 "rules for hosts say that the AI agents still reach their service ($how), and nothing more in an app without a network"
else fail AR-16 "an app without a network $a, with one $b, no such rule, and no agent, $c (want 0/1/1/1/1/0 0/1/1/1 0/0/0/0)" "$q"$'\n'"$o"; fi

# ---- AR-17 --------------------------------------------------------------
VARS='{"capabilities":{"env_vars":{"blocked_read":["AR_KEY"],"allowed_read":["AR_OTHER"],"blocked_write":["AR_KEY"],"allowed_write":["AR_OTHER"]}}}'
KEYS="The key for its AI agents is still taken from AR_KEY."
project hush '{"mode":"enforce","capabilities":{"env_vars":{"read":false,"write":false}},'"$(helper)"'}' <<<"$TALK"
app hush "$VARS" "$how"; q="$OUT"; a="$RC/$(grep -c '^DONE' <<<"$q")/$(grep -cF "$KEYS" <<<"$q")/$(grep -c ': 0 of 4 settings' <<<"$q")/$(grep -c 'No effect.*allowed_read.*allowed_write.*blocked_read.*blocked_write' <<<"$q")"
app open "$VARS" "$how"; o="$OUT"; b="$RC/$(grep -c '^DONE' <<<"$o")/$(grep -cF "$KEYS" <<<"$o")/$(grep -c ': 4 of 4 settings' <<<"$o")"
app open '{"capabilities":{"env_vars":{"blocked_write":["AR_KEY"]}}}' "$how"; c="$RC/$(grep -cF "$KEYS" <<<"$OUT")"   # about what it sets
app mode "$VARS" x; c+="/$RC/$(grep -cF 'AI agents' <<<"$OUT")"
if [ "$a $b $c" = "0/1/1/1/1 0/1/1/1 0/0/0/0" ]; then pass AR-17 "rules for variables say where the agents' key still comes from ($how), and count for nothing in an app that reads none"
else fail AR-17 "an app that reads none $a, one that does $b, a list for what it sets, and no agent, $c (want 0/1/1/1/1 0/1/1/1 0/0/0/0)" "$q"$'\n'"$o"; fi
project seen '{"mode":"enforce","capabilities":{"env_vars":{"read":false}}}' <<'N'
main { let v = <<python
import os
os.environ.get("AR_NAME", "nothing")
>>
  print("SAW " + v) }
N
app seen ""; a="$RC/$(grep '^SAW' <<<"$OUT")"; no_py="$OUT"
HIDE='{"capabilities":{"env_vars":{"blocked_read":["AR_NAME"]}}}'
app seen "$HIDE"; b="$RC/$(grep '^SAW' <<<"$OUT")/$(grep -c ': 1 of 1 settings' <<<"$OUT")"
if [ "${a%%/*}" != 0 ]; then skip AR-17b "no Python block runs here: $(grep -m1 -iE 'python|error' <<<"$no_py")"
elif [ "$a $b" = "0/SAW there 0/SAW nothing/1" ]; then pass AR-17b "a variable a Python block could see is kept from it, and that counts"
else fail AR-17b "without a rule $a, with one $b (want 0/SAW there and 0/SAW nothing/1)" "$OUT"; fi
# The same where NAAb loads no Python and the block is a program it starts, as always on Windows
mkdir -p "$W/shim"; printf '#!/bin/sh\nexec "%s" "$@"\n' "$(python3 -I -c 'import os, sys; print(os.path.realpath(sys.executable))')" > "$W/shim/python3"; chmod +x "$W/shim/python3"
project apart '{"mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"env_vars":{"read":false}}}' < "$W/seen/p/ask.naab"
apart() { PATH="$W/shim:$PATH" app apart "$1"; }
apart ""; a="$RC/$(grep '^SAW' <<<"$OUT")"; no_py="$OUT"
apart "$HIDE"; b="$RC/$(grep '^SAW' <<<"$OUT")/$(grep -c ': 1 of 1 settings' <<<"$OUT")"
if grep -q '^Python blocks: inside NAAb' <<<"$(PATH="$W/shim:$PATH" "$NAAB" version 2>/dev/null)"; then skip AR-17d "Python is loaded here whatever python3 is"
elif [ "${a%%/*}" != 0 ]; then skip AR-17d "no separate Python runs here: $(grep -m1 -iE 'python|error|confine' <<<"$no_py")"
elif [ "$a $b" = "0/SAW there 0/SAW nothing/1" ]; then pass AR-17d "the same where the Python block is a program of its own"
else fail AR-17d "without a rule $a, with one $b (want 0/SAW there and 0/SAW nothing/1)" "$OUT"; fi

# ---- AR-18 --------------------------------------------------------------
OFF='{"code_quality":{"no_secrets":{"enabled":false}},"restrictions":{"crypto":false}}'
ADVICE="presence of its block"
app mode "$OFF" x; a="$RC/$(grep -c ': 0 of 2 settings' <<<"$OUT")/$(grep -c 'No effect.*no_secrets.*crypto' <<<"$OUT")/$(grep -c "$ADVICE" <<<"$OUT")"; o="$OUT"
mkdir -p "$W/plain"; printf '%s' '{"mode":"enforce","code_quality":{"no_secrets":{"enabled":false}}}' > "$W/plain/govern.json"; echo 'main { print("DONE") }' > "$W/plain/p.naab"
c="$(cd "$W/plain" && timeout 60 "$NAAB" run p.naab 2>&1 < /dev/null | grep -c "$ADVICE")"
if [ "$a $c" = "0/1/1/0 1" ]; then pass AR-18 "a check written as off has no effect, and no advice is given about a project's file (c: in a project it is)"
else fail AR-18 "the app $a, a project $c (want 0/1/1/0 1)" "$o"; fi

# ---- AR-19 --------------------------------------------------------------
BOX='{"security":{"sandbox_level":"restricted"}}'
project box '{"mode":"enforce"}' <<<'use file
main { print("GOT " + file.read("in/a.txt")) }'
app box "$BOX"; o="$OUT"; a="$RC/$(grep -c '^GOT' <<<"$o")/$(grep -c 'The rules of this app, or your own rules for it, set that level' <<<"$o")/$(grep -ciE 'project (owner|configuration)' <<<"$o")"
app box ""; c="$RC/$(grep -c '^GOT' <<<"$OUT")"
printf '%s' "$BOX" | sed 's/{/{"mode":"enforce",/' > "$W/box/p/govern.json"; mkdir -p "$W/box/p/in"; echo a > "$W/box/p/in/a.txt"
c+="/$(cd "$W/box/p" && timeout 60 "$NAAB" run ask.naab 2>&1 < /dev/null | grep -c 'The project owner can adjust the sandbox level')"
if [ "$a $c" = "1/0/1/0 0/1/1" ]; then pass AR-19 "a refusal by the sandbox level names the rules that set it (c: in a project, its owner)"
else fail AR-19 "the app $a, without the person's rules and as a project $c (want 1/0/1/0 0/1/1)" "$o"; fi

# ---- AR-20 --------------------------------------------------------------
# An app that may use shell, and a person who takes that away: a decision, no mistake in a project.
TWO='use env
main { let a = env.get_args()
  if a[0] == "js" { let v = <<javascript
1
>>
  }
  if a[0] == "sh" { let v = <<shell
echo hi
>>
  }
  print("DONE") }'
SHELLS='"mode":"enforce","security":{"sandbox_level":"elevated"},"languages":{"allowed":["javascript","shell"]}'
project contra '{'"$SHELLS"',"capabilities":{"shell":{"enabled":true}}}' <<<"$TWO"
app contra '{"capabilities":{"shell":false}}' js; a="$RC/$(grep -c '^DONE' <<<"$OUT")/$(grep -c 'CONTRA-0' <<<"$OUT")"; first="$OUT"
app contra '{"capabilities":{"shell":false}}' sh; a+=" $([ "$RC" = 0 ] && echo ran || echo stopped)/$(grep -c '^DONE' <<<"$OUT")"
app contra '{"capabilities":{"shell":{"blocked_commands":["reboot"]}}}' js; b="$RC/$(grep -c 'WARNING contradiction.CONTRA-010' <<<"$OUT")/$(grep -c 'Your rules can refuse that too' <<<"$OUT")/$(grep -c 'Enable restrictions' <<<"$OUT")"; second="$OUT"
mkdir -p "$W/contra/own"; cp "$W/contra/p/ask.naab" "$W/contra/own/"; printf '%s\n' '{'"$SHELLS"',"capabilities":{"shell":{"enabled":false}}}' > "$W/contra/own/govern.json"
OUT="$(cd "$W/contra/own" && timeout 60 "$NAAB" run ask.naab js 2>&1 < /dev/null)"; c="$([ $? = 0 ] && echo ran || echo stopped)/$(grep -c 'Rule: contradiction.CONTRA-001' <<<"$OUT")"
# The author's own contradiction is still said when the person's rules are about something else.
project contra2 '{'"$SHELLS"',"capabilities":{"shell":{"enabled":true,"blocked_commands":["reboot"]}}}' <<<"$TWO"
app contra2 '{"limits":{"execution":{"call_depth":50}}}' js; d="$RC/$(grep -c 'WARNING contradiction.CONTRA-010' <<<"$OUT")/$(grep -c 'Your rules can refuse that too' <<<"$OUT")"
if [ "$a | $b | $c | $d" = "0/1/0 stopped/0 | 0/1/1/0 | stopped/1 | 0/1/0" ]; then
    pass AR-20 "what a person takes away is no mistake in the app's rules: it runs on without it (c: in a project, and by the app's author, it is said)"
else fail AR-20 "shell off '$a' (want 0/1/0 stopped/0), a blocked command $b (want 0/1/1/0), a project $c (want stopped/1), the author's own $d (want 0/1/0)" "$first"$'\n'"$second"; fi

# ---- AR-21 --------------------------------------------------------------
# Every refusal of AR-01's stricter values that names its rule.
n=0; bad=""
for f in "$W"/all/r/*/said.strict "$W"/bare/r/*/said.strict; do
    [ -f "$f" ] && grep -q '^  Rule: ' "$f" || continue
    n=$((n+1)); grep -q 'Your own rules for this app' "$f" || bad+="$(head -1 "$f"): the person's rule is not named"$'\n'
    ! grep -qE '^  Example:|[Cc]ontact the project owner' "$f" || bad+="$(head -1 "$f"): advice for a programmer"$'\n'
done
app mode "" write in/w.txt; c="$RC/$(grep -c 'Your own rules' <<<"$OUT")/$(grep -c '^  Help:' <<<"$OUT")"
if [ -z "$bad" ] && [ "$n" -ge 50 ] && [ "$c" = 3/0/1 ]; then pass AR-21 "$n refusals each name the person's rule behind them, without a programmer's example (c: one by the app's own rules says what it did)"
else fail AR-21 "$n refusals, by the app's own rules $c (want 3/0/1)" "$bad"; fi

# ---- AR-24 --------------------------------------------------------------
PLACE="^  At: (line [0-9]+(, in function '[^']*')?|in function '[^']*')\$"
app box "$BOX"; a="$RC/$(grep -c 'have a line about this: security.sandbox_level' <<<"$OUT")"; o="$OUT"
project tight '{"mode":"enforce","security":{"sandbox_level":"restricted"}}' <<<'use file
main { print("GOT " + file.read("in/a.txt")) }'
app tight ""; a+=" $RC/$(grep -c 'Your own rules for this app' <<<"$OUT")/$(grep -c 'The rules of this app, or your own rules' <<<"$OUT")"
p=0; for f in "$W"/all/r/*/said.strict "$W"/bare/r/*/said.strict; do
    [ -f "$f" ] && grep -q 'Your own rules for this app' "$f" && grep -qE "$PLACE" "$f" && { p=$((p+1)); o="$(cat "$f")"; }
done
project deep '{"mode":"enforce","limits":{"execution":{"call_depth":5}}}' <<<'fn f(n) { return f(n + 1) }
main { f(0) }'
app deep ""; c="$RC/$(grep -cE "$PLACE" <<<"$OUT")"
app deep '{"limits":{"execution":{"call_depth":3}}}'; c+=" $RC/$(grep -cE "$PLACE" <<<"$OUT")"
if [ "$a|$p|$c" = "1/1 1/0/1|0|3/1 3/0" ]; then pass AR-24 "the sandbox's refusal names the person's line, and no refusal by a line of theirs names a place in the program (c: the app's own do)"
else fail AR-24 "the sandbox $a (want 1/1 1/0/1), $p refusals with a place (want 0), call depth $c (want 3/1 3/0)" "$o"; fi

# ---- AR-22 --------------------------------------------------------------
project late '{"mode":"enforce","limits":{"execution":{"timeout_seconds":2}}}' <<<'main { while true { let i = 1 } }'
app late '{"runtime":{"timeout":1}}'; a="$RC/$(grep -c 'is used up (1 seconds)' <<<"$OUT")/$(grep -c 'have a line about this: runtime.timeout' <<<"$OUT")/$(grep -cE 'script|ask.naab' <<<"$OUT")"; first="$OUT"
app late ""; b="$RC/$(grep -c 'is used up (2 seconds)' <<<"$OUT")/$(grep -c 'Your own rules' <<<"$OUT")/$(grep -cE 'script|ask.naab' <<<"$OUT")"
if [ "$a $b" = "1/1/1/0 1/1/0/0" ]; then pass AR-22 "an app that is out of time says so, and whether the person's rules set that"
else fail AR-22 "the person's second $a (want 1/1/1/0), the author's two $b (want 1/1/0/0)" "$first"$'\n'"$OUT"; fi

# ---- AR-23 --------------------------------------------------------------
# blocked LIST -- settings counted / said to lie outside / said not to be there
blocked() { app paths "$(fs "\"blocked_paths\":[$1]")" read in/a.txt; printf '%s/%s/%s ' "$(grep -oE '[01] of 1 settings' <<<"$OUT" | cut -c1)" "$(grep -c 'changes nothing: that is outside' <<<"$OUT")" "$(grep -c 'Not there now' <<<"$OUT")"; }
there="$(blocked '"in/a.txt"'; blocked '"in"'; blocked '"in/deep/open/o.txt"')"
out="$(blocked '"/ar-nowhere.txt"'; blocked '"../a.txt"')"; not="$(blocked '"in/b.txt"'; blocked '"in/$USER/a.txt","in/a.txt"')"
app paths "$(fs '"blocked_paths":["in/b.txt","in/a.txt","/c.txt"]')" read in/a.txt; e="$RC/$(grep -cE 'Blocking "/c.txt" changes' <<<"$OUT")/$(grep -cE 'blocked by it: "in/b.txt"$' <<<"$OUT")"; mixed="$OUT"
project noshell '{"mode":"enforce","capabilities":{"shell":{"enabled":false}}}' <<<"$SMALL"
app noshell '{"capabilities":{"shell":{"blocked_commands":["rm"]}}}' read in/a.txt; g="$(grep -oE '[01] of 1 settings' <<<"$OUT" | cut -c1)"   # an app that starts no program
app all '{"capabilities":{"shell":{"blocked_commands":["rm"]}}}' js; g+="$(grep -oE '[01] of 1 settings' <<<"$OUT" | cut -c1)"
refused paths "$(fs '"blocked_paths":[""]')" 'has an empty text in its list, "", which names nothing'; f=$?
if [ "$there|$out|$not|$e|$g|$f" = "1/0/0 1/0/0 1/0/0 |0/1/0 0/1/0 |1/0/1 1/0/1 |3/1/1|01|0" ]; then pass AR-23 "a name that blocks nothing is named: outside of what the app reads, or not there; and blocked commands count where a program can be started (c: names that are there, an app that starts one)"
else fail AR-23 "there '$there' outside '$out' not there '$not' mixed $e commands $g empty $f" "want 1/0/0 1/0/0 1/0/0 |0/1/0 0/1/0 |1/0/1 1/0/1 |3/1/1|01|0
$mixed"; fi

# ---- AR-15 --------------------------------------------------------------
WRITTEN="$(python3 -I - "$REPO/docs/one-file-apps.md" <<'P'
import re, sys
t = open(sys.argv[1], encoding="utf-8").read()
t = t[t.index("## Give an app stricter rules"):]
t = t[:t.index("\n## ", 5)]
out = []
for row in re.findall(r"^\| [^|]+ \| (`.*) \|$", t, re.M):   # "`a.b`: `c`, `d`; `e.f`, `g.h`"
    for part in row.split(";"):
        inside = ""
        for word, colon in re.findall(r"`([^`]+)`(:?)", part):
            if colon: inside = word + "."
            elif word != "true": out.append(word if "." in word else inside + word)
out = [w.replace("agents.NAME.", "agents.<>.").replace("languages.per_language.", "languages.per_language.<>.") for w in out]
sys.stdout.buffer.write("\n".join(sorted(out)).encode())
P
)"
FULL="$(grep -vxE 'mode|capabilities\.(shell|network|filesystem)' <<<"$ENGINE")"   # the short forms, and "mode", are said in words
if [ "$WRITTEN" = "$FULL" ]; then pass AR-15 "docs/one-file-apps.md names the same $(wc -l <<<"$FULL") settings"; else fail AR-15 "the table there and the engine differ" "$(diff <(echo "$FULL") <(echo "$WRITTEN"))"; fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" -eq 0 ]

# Kill table: each part of layUserRules() replaced or taken out, rebuilt, this suite run.
# Three were caught only after an arm was sharpened (AR-02, the second case of AR-06,
# AR-08b). One changed nothing, and the line it took out is gone.
#   a limit is taken when it is looser                                 AR-01
#   a language's own limit is left                                     AR-08
#   an agent allowed no turn is allowed the person's five              AR-08b
#   two allow lists with nothing in common go on                       AR-06
#   the person's list replaces the app's                               AR-01 AR-06
#   the app's block does not hold inside the person's folder           AR-06
#   the person's block does not hold around the app's folder           AR-06
#   a soft check stays soft in an app that lets it through             AR-07
#   a check without a level has the engine's default                   AR-01 AR-01b AR-07
#   a setting that is not in the list is passed over                   AR-03 AR-03b
#   a setting without effect is not said                               AR-01 AR-05 AR-07
#   a language nobody knows is taken                                   AR-04
#   a number too large is taken                                        AR-04
#   zero is taken                                                      AR-04
#   an empty allow list is taken                                       AR-01b AR-04
#   "mode" lowers the app's                                            AR-05
#   a relative path starts at the file                                 AR-01 AR-01b AR-06 AR-12
#   the file is not protected                                          AR-09 AR-09s
#   the record does not tell the rules apart                           AR-01b AR-11
#   any run reads the variable                                         AR-14
#   the language lists other parts of the engine read are not written  AR-02
# 2027-01-01 (A414):
#   a pattern, a "?" or "~" in a path is taken, or a real name refused AR-04c
#   one of the two path lists, or of the variables, is not looked at   AR-04c
#   hosts count in an app without a network                            AR-16
#   the word about the agents is missing, or said without an agent     AR-16
# The same day (A419):
#   a list for variables counts in an app that reads, or sets, none    AR-17
#   ... does not count where a Python block could see one              AR-17b
#   ... nor where that block is a program of its own                   AR-17d
#   (that the list is laid even when this judgement is wrong shows only
#   with both faults: the block then does not see it, and 0 are counted)
#   the word about the agents' key is missing, is said about a list
#   for what the app sets, or without an agent                         AR-17
#   a check written as off is handed on to the loader                  AR-18
#   the sandbox's refusal words an app as a project, or the reverse    AR-19
# The same day (A424):
#   the two sides' rules are held against each other, or the author's
#   own contradiction is not said, or the advice is a project's        AR-20
#   the person's line is not named, or the help for a programmer is
#   shown; a check, a language or a limit under its other name         AR-21
#   the end of the time is a place in the program, or whose limit it
#   was is not said                                                    AR-22
#   a name outside, or not there, is not named, or counts; "" has the
#   words of a list; blocked commands count where nothing is started   AR-23
# 2027-01-02 (A428):
#   the sandbox's refusal without the person's line, a place in the
#   program in a refusal by their line, or taken out of every refusal  AR-24
