#!/usr/bin/env bash
# test_names_not_patterns.sh -- a pattern in a list of names refuses the file (A416)
#
# A path or a variable in govern.json is a name, compared as written. Under
# "blocked_paths": ["*.key"] every key file was read, exit 0, without a word; the
# same held for "secrets/*", "~/.ssh" and "AWS_*", and for every other list of
# paths or variables. Such a file is refused at load now (exit 4), as one with a
# '*' in a host is (A147), and the message says what to write instead.
#
#   NP-00  every setting whose name speaks of paths, files or variables, taken
#          from the loader's own list of keys, either refuses a pattern or is in
#          this suite's table with the reason why not
#   NP-01  each kind of pattern: exit 4, the program did not run, and the message
#          names the setting, the entry and what to write (c: names load)
#   NP-02  what the message advises holds: with it the file or the variable is
#          refused (c: without a rule it is read; with the pattern nothing runs)
#   NP-03  every such line is named at once, in audit and off as in enforce
#   NP-04  a line in a parent file refuses the child, and the parent is named
#   NP-05  a file really called that can still be named, and the rule holds (c:
#          without the file it is refused). Not on Windows: no such name there
#   NP-06  a file changed while the program runs: not taken, and the rules from
#          before still hold (c: the same change without the pattern is taken)
#   NP-07  every command that loads the rules says it and ends with 4 (c: with a
#          name none does); signing too, so no such file gets a new signature
#   NP-08  a role's blocked paths are also looked for in replies: the message
#          gives the line for the files and the one for the replies
#   NP-12  a name with a shell's "$HOME" or "%USERPROFILE%" in front, or with spaces
#          around it, covers nothing either (A419): refused, with what to write; for a
#          variable "$NAME" is its value (c: a folder called "$id", a name with a space or
#          a $ inside, and such a name that is really there, load)
#   NP-09  ... and those lines hold: the same replies are refused (c: a reply
#          without the name is shown; c: the old line, where a file is called that)
#   NP-10  no config in this repository holds one, and every preset of
#          `naab-lang init` loads
#   NP-11  an app whose author named a file called that starts where the file is
#          not (c: `naab-lang build` refuses the pattern). Not on Windows
#
# Red first (observed 2027-01-01 on the program before this change): all but
# NP-01c, NP-09 and NP-10 fail. NP-09 passes there because it measures what a
# role's old lines did, and NP-10 reads files.
#
# Kill table: at the end of this file.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${1:-$ROOT/build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="$(dirname "$NAAB")/naab-gov"
[ -x "$GOV" ] || [ ! -x "$GOV.exe" ] || GOV="$GOV.exe"
# shellcheck source=/dev/null
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
# shellcheck source=/dev/null
source "$SCRIPT_DIR/../helpers/native_path.sh"
# shellcheck source=/dev/null
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
# shellcheck source=/dev/null
source "$SCRIPT_DIR/../helpers/config_swap.sh"
setup_isolated_trust
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_names_XXXXXX")
trap 'stop_stub 2>/dev/null; stop_swap_operators 2>/dev/null; rm -rf "$W"; teardown_isolated_trust' EXIT

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       | /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
WIN=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WIN=1 ;; esac

echo "=== A list of names holds names, not patterns (A416) ==="
[ -x "$NAAB" ] && [ -x "$GOV" ] || { skip "NP-00" "naab-lang or naab-gov is not built"; echo "=== Results: 0 passed, 0 failed, 1 skipped ==="; exit 0; }

# The project: what a rule could protect, and a program that reads what it is told.
P="$W/p"; mkdir -p "$P/vault/deep" "$P/home/.ssh"
echo TOK-KEY > "$P/a.key"; echo TOK-VAULT > "$P/vault/deep/s.txt"; echo TOK-SSH > "$P/home/.ssh/id"
cat > "$P/read.naab" <<'E'
use file
use env
main {
    print("RAN")
    print("GOT " + file.read(env.get("NP_FILE")))
}
E
cat > "$P/var.naab" <<'E'
use env
main {
    print("RAN")
    print("GOT " + env.get("NP_ONE"))
}
E
export NP_ONE="TOK-ONE"

# at PROGRAM CONFIG -> OUT, RC   (in the project, NP_FILE from the caller)
at() {
    printf '%s' "$2" > "$P/govern.json"
    OUT=$(cd "$P" && "$NAAB" run "$1" 2>&1 </dev/null); RC=$?
}
caps() { printf '{"mode":"%s","security":{"sandbox_level":"elevated"},"capabilities":{%s}%s}' "${MODE:-enforce}" "$1" "${2:-}"; }
fs()   { caps "\"filesystem\":{\"mode\":\"read\",$1}" "${2:-}"; }
vars() { caps "\"env_vars\":{$1}"; }

# --- NP-00 ------------------------------------------------------------------
# The loader's own keys, so a new list of paths or variables is met here.
python3 - "$ROOT/src/runtime/governance_known_keys.inc" "$W" > "$W/keys.out" <<'PY'
import json, re, sys
inc, out = sys.argv[1:3]
keys = []
for line in open(inc, encoding="utf-8"):
    line = line.strip().rstrip(",")
    if line.startswith('"'):
        keys.append("".join(re.findall(r'"([^"]*)"', line)).replace("\\x1f", "."))
speaks = re.compile(r"(?<!x)path|file|dir|folder|glob(?!al)|exclude|ignore|watch|vars|(blocked|allowed)_(read|write)|prefix")
# Not a list of paths or of variables, or one that says so itself.
why = {
    "approval.store_path": "one path", "audit.output_file": "one path", "baselines.path": "one path",
    "telemetry.output_file": "one path", "telemetry.transcript.output_file": "one path",
    "scoring_calibration.path": "one path", "governance_baseline.path": "one path",
    "code_quality.drift_detection.baseline_path": "one path", "guidance.sources.*.path": "one path",
    "guidance.sources.[].path": "one path", "governance_plugins.[].file": "one path; a plugin that does not load refuses the run",
    "polyglot_optimization.calibration.calibration_path": "one path, '~/' is read there",
    "polyglot_optimization.profiling.profile_path": "one path, '~/' is read there",
    "polyglot_optimization.verification.drift_tracking.path": "one path, '~/' is read there",
    "capabilities.env_vars": "a section", "capabilities.filesystem": "a section or a mode",
    "capabilities.filesystem.allow_absolute_paths": "a switch", "capabilities.filesystem.allow_hidden_files": "a switch",
    "capabilities.filesystem.max_file_size": "a number", "capabilities.filesystem.max_files": "a number",
    "capabilities.network.ignore_operator_proxy": "a switch", "capabilities.shell.allow_redirects": "a switch",
    "code_quality.complexity_floor.target_prefixes": "beginnings of function names",
    "code_quality.no_mock_data.function_prefixes": "beginnings of function names",
    "code_quality.no_mock_data.variable_prefixes": "beginnings of names in code",
    "code_quality.no_mock_data.ignore_in_test_context": "a switch", "code_quality.no_path_traversal": "a check",
    "context_drift.signals.exclude_infrastructure_errors": "a switch",
    "limits.rate.max_file_ops_per_second": "a number", "meta.environment.env_prefix": "one beginning",
    "output.file_output": "a section", "project_context.extract.custom_directives": "a switch",
    "project_context.max_file_size_kb": "a number", "security.blocked_paths": "read by nothing, and the loader says so",
}
lists = []
for k in keys:
    if k.startswith("!") or not speaks.search(k.split(".")[-1]):
        continue
    if any(k == w or k.startswith(w + ".") and k not in why and w in ("output.file_output", "code_quality.no_path_traversal") for w in why):
        continue
    lists.append(k)
for w in why:
    if w not in keys:
        print("GONE", w)
for n, k in enumerate(lists):
    for which, entry in (("bad", "zz*"), ("good", "zz")):
        cfg = {"mode": "enforce"}
        at = cfg
        parts = [("w" if p == "*" else p) for p in k.split(".")]
        for p in parts[:-1]:
            at = at.setdefault(p, {"provider": "gemini", "model": "m", "api_key_env": "K"} if p == "w" else {})
        at[parts[-1]] = [entry]
        json.dump(cfg, open("%s/key%d.%s.json" % (out, n, which), "w", encoding="utf-8", newline="\n"))
    print("LIST", n, ".".join(parts))
PY
printf 'main {\n    print("RAN")\n}\n' > "$P/ran.naab"
bad=""; lists=0
while read -r word n key; do
    key="${key%$'\r'}"
    if [ "$word" = GONE ]; then bad+="the table names $n, which is no setting"$'\n'; continue; fi
    lists=$((lists+1))
    at ran.naab "$(cat "$W/key$n.bad.json")"
    [ "$RC" = 4 ] && grep -qF -- "- $key: \"zz*\"" <<<"$OUT" && ! grep -q '^RAN' <<<"$OUT" || bad+="$key took a pattern (exit $RC)"$'\n'
    at ran.naab "$(cat "$W/key$n.good.json")"
    grep -q 'does not do what it says' <<<"$OUT" && bad+="$key refused a name"$'\n'
done < "$W/keys.out"
if [ -z "$bad" ] && [ "$lists" -ge 16 ]; then pass "NP-00" "$lists lists of paths and variables, found from the loader's keys, each refuse a pattern"
else fail "NP-00" "a list takes a pattern, or the table is out of date ($lists lists)" "$bad$(head -3 "$W/keys.out")"; fi

# --- NP-01 ------------------------------------------------------------------
HOME_EX="(/home|/Users|C:/Users)/you"
bad=""; n=0
while IFS='|' read -r list entry want; do
    [ -n "$list" ] || continue
    n=$((n+1))
    case "$list" in
        *_read|*_write|*_vars|*_prefixes) at ran.naab "$(vars "\"$list\":[\"$entry\"]")"; key="capabilities.env_vars.$list" ;;
        protected_paths|test_paths) at ran.naab "{\"mode\":\"enforce\",\"patch_check\":{\"$list\":[\"$entry\"]}}"; key="patch_check.$list" ;;
        watch_files|ignore_files) at ran.naab "{\"mode\":\"enforce\",\"project_context\":{\"$list\":[\"$entry\"]}}"; key="project_context.$list" ;;
        files) at ran.naab "{\"mode\":\"enforce\",\"app\":{\"files\":[\"$entry\"]}}"; key="app.files" ;;
        *) at ran.naab "$(fs "\"$list\":[\"$entry\"]")"; key="capabilities.filesystem.$list" ;;
    esac
    line=$(grep -F -- "- $key: \"$entry\" would cover nothing: " <<<"$OUT")
    { [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT" && grep -qE -- "$want" <<<"$line"; } || bad+="$key $entry: exit $RC, $line"$'\n'
done <<E
blocked_paths|secrets/*|Write "secrets/" for everything in that folder\.\$
blocked_paths|secrets/**|Write "secrets/" for everything in that folder\.\$
blocked_paths|*|Write "\." for everything in the folder that relative paths start from\.\$
blocked_paths|*.key|A file ending cannot be blocked today\. Write the name of each file, or of the folder they are in\.\$
blocked_paths|src/*.py|A file ending cannot be blocked today\. Write the name of each file, or "src/" for everything in that folder\.\$
blocked_paths|a?.txt|pattern\. Write the name of each file, or of the folder they are in\.\$
blocked_paths|**/id_rsa|pattern\. Write each path in full, or of the folder they are in\.\$
blocked_paths|/home/*/.ssh|pattern\. Write each path in full, or "/home/" for everything in that folder\.\$
blocked_paths|~/.ssh|write out the path of your home folder, such as "$HOME_EX/\.ssh"\.\$
blocked_paths|~|write out the path of your home folder, such as "$HOME_EX"\.\$
blocked_paths|~/.ssh/*|home folder; and a path .* Write "$HOME_EX/\.ssh/" for everything in that folder\.\$
allowed_paths|*.csv|A file ending cannot be allowed today\.
allowed_paths|src/**|Write "src/" for everything in that folder\.\$
files|data/*|Write "data/" for everything in that folder\.\$
protected_paths|src/*|Write "src/" for everything in that folder\.\$
test_paths|spec/*.py|A file ending cannot be named today\. Write the name of each file, or "spec/"
watch_files|docs/*.md|pattern\. Write the name of each file\.\$
ignore_files|*.md|pattern\. Write the name of each file\.\$
blocked_read|AWS_*|nothing: write the whole name of each variable\.\$
allowed_read|AWS_KE?|nothing: write the whole name of each variable\.\$
blocked_write|*|nothing: write the whole name of each variable\.\$
allowed_subprocess_vars|LC_*|nothing: write the whole name of each variable\.\$
blocked_subprocess_vars|AWS_*|each variable, or "AWS_" in blocked_subprocess_prefixes, which covers the programs NAAb starts and not the program itself\.\$
blocked_subprocess_prefixes|AWS_*|write the beginning of the names as it is, "AWS_"\.\$
E
if [ -z "$bad" ] && [ "$n" = 24 ]; then pass "NP-01" "$n patterns are refused, each with what to write instead"
else fail "NP-01" "a pattern was taken, or the advice is not the one expected (of $n)" "$bad"; fi
bad=""
for e in secrets/ nothing/there.txt "[id]/page.js" "~old.txt" "a~b" "x/~/y" "."; do
    at ran.naab "$(fs "\"blocked_paths\":[\"$e\"]")"
    grep -q 'does not do what it says' <<<"$OUT" && bad+="$e: exit $RC"$'\n'
done
at ran.naab "$(vars '"blocked_read":["AWS_KEY"],"blocked_subprocess_prefixes":["AWS_"]')"
grep -q '^RAN' <<<"$OUT" || bad+="plain variables: exit $RC"$'\n'
at ran.naab "$(fs '"blocked_paths":["secrets/"]')"
grep -q '^RAN' <<<"$OUT" || bad+="secrets/: exit $RC"$'\n'
[ -z "$bad" ] && pass "NP-01c" "CONTROL: names load, those with a [, or a ~ that is not at the start of a path, too" \
              || fail "NP-01c" "a name was refused" "$bad$OUT"

# --- NP-02 ------------------------------------------------------------------
# holds FILE PATTERN ADVISED: read without a rule, nothing runs under the
# pattern, and under what the message advises the file is refused.
holds() {
    export NP_FILE="$1"
    at read.naab "$(fs '"blocked_paths":[]')";            grep -q '^GOT TOK' <<<"$OUT" || { echo "$1 is not readable without a rule (exit $RC)"; return; }
    at read.naab "$(fs "\"blocked_paths\":[\"$2\"]")";    [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT" || { echo "$2: exit $RC"; return; }
    at read.naab "$(fs "\"blocked_paths\":[\"$3\"]")";    [ "$RC" = 3 ] && ! grep -q 'TOK' <<<"$OUT" || echo "$3 does not hold $1 (exit $RC)"
}
NATIVE_HOME="$(native_path "$P/home")"
bad="$(holds vault/deep/s.txt 'vault/*' 'vault/'; holds a.key '*' '.'; holds a.key '*.key' 'a.key'
       holds "$NATIVE_HOME/.ssh/id" '~/.ssh' "$NATIVE_HOME/.ssh")"
at var.naab "$(vars '"blocked_read":[]')";          grep -q '^GOT TOK-ONE' <<<"$OUT" || bad+=" the variable is not readable without a rule"
at var.naab "$(vars '"blocked_read":["NP_*"]')";    [ "$RC" = 4 ] || bad+=" NP_*: exit $RC"
at var.naab "$(vars '"blocked_read":["NP_ONE"]')";  [ "$RC" = 3 ] && ! grep -q 'TOK' <<<"$OUT" || bad+=" NP_ONE does not hold (exit $RC)"
[ -z "$bad" ] && pass "NP-02" "what the message advises holds the file, the folder, the home folder and the variable" \
              || fail "NP-02" "the advice does not do what the pattern was meant to" "$bad"

# --- NP-03 ------------------------------------------------------------------
bad=""
for MODE in enforce audit off; do
    at ran.naab "$(caps '"filesystem":{"mode":"read","blocked_paths":["*.key","ok.txt","~/x"]},"env_vars":{"blocked_read":["A*"]}')"
    [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT" && [ "$(grep -c 'would cover nothing' <<<"$OUT")" = 3 ] || bad+="$MODE: exit $RC"$'\n'
done
MODE=enforce
at ran.naab "$(fs '"blocked_paths":"*.key"')"   # one entry, written without the [ ]
[ "$RC" = 4 ] && grep -qF '"*.key" would cover nothing' <<<"$OUT" || bad+="one string: exit $RC"$'\n'
[ -z "$bad" ] && pass "NP-03" "three such lines are named at once, under enforce, audit and off; one without the [ ] too" || fail "NP-03" "not all named, or the program ran" "$bad$OUT"

# --- NP-04 ------------------------------------------------------------------
fs '"blocked_paths":["vault/*"]' > "$P/parent.json"
at ran.naab '{"mode":"enforce","extends":"./parent.json"}'
A="$RC"; AO="$OUT"
fs '"blocked_paths":["vault/"]' > "$P/parent.json"
at ran.naab '{"mode":"enforce","extends":"./parent.json"}'
if [ "$A" = 4 ] && ! grep -q '^RAN' <<<"$AO" && grep -q 'Correct .*parent\.json:' <<<"$AO" && grep -q '^RAN' <<<"$OUT"; then
    pass "NP-04" "a pattern in a parent file refuses the child and names the parent (c: a name does not)"
else fail "NP-04" "a parent's pattern was taken, or the file is not named" "pattern $A, name $RC"$'\n'"$AO"; fi
rm -f "$P/parent.json"

# --- NP-05 ------------------------------------------------------------------
if [ -n "$WIN" ]; then skip "NP-05" "no file can have such a name on Windows"; else
    export NP_FILE='o*d?.txt'
    at read.naab "$(fs '"blocked_paths":["o*d?.txt"]')"; before="$RC"
    echo TOK-ODD > "$P/o*d?.txt"
    at read.naab "$(fs '"blocked_paths":["o*d?.txt"]')"
    rule="$RC"; grep -q TOK <<<"$OUT" && rule="read"
    at read.naab "$(fs '"blocked_paths":[]')"
    [ "$before" = 4 ] && [ "$rule" = 3 ] && grep -q '^GOT TOK-ODD' <<<"$OUT" \
        && pass "NP-05" "a file really called o*d?.txt can be named, and the rule holds it (c: without the file, refused)" \
        || fail "NP-05" "a real name with a * is not taken as one" "without the file $before, with it $rule, without a rule $RC"
    rm -f "$P/o*d?.txt"
fi

# --- NP-06 ------------------------------------------------------------------
K="$W/key"; "$NAAB" --keygen "$K" >/dev/null 2>&1; "$NAAB" --trust-key "$K.pub" >/dev/null 2>&1
export NAAB_SIGNING_KEY="$K"
R="$W/r"; mkdir -p "$R/plain" "$R/star"
cat > "$R/p.naab" <<'E'
use file
use env
use time
main {
    print("FIRST " + env.get("NP_ONE"))
    file.copy("request.txt", ".swapq/.swap_req")
    file.write(".swapq/.swap_req.ready", "x")
    let waited = 0
    while !file.exists(".swapq/.swap_done") && waited < 600 {
        time.sleep(0.05)
        waited = waited + 1
    }
    print("SWAPPED " + string(file.exists(".swapq/.swap_done")))
    print("THEN " + env.get("NP_ONE"))
}
E
rcfg() { printf '{"mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"filesystem":{"mode":"write","blocked_paths":[%s]},"env_vars":{"blocked_read":[%s]}}}' "$1" "$2"; }
sign() { (cd "$1" && "$NAAB" --sign-governance >/dev/null 2>&1); }
swap_to() {  # swap_to DIR -> OUT, RC: start under the base, swap DIR's files in
    rcfg '"vault/"' '"NP_OTHER"' > "$R/govern.json"; sign "$R"
    start_swap_operator "$R"
    # The operator is a shell, so these are the shell's own paths.
    printf '%s\t%s\n' "$R/$1/govern.json.sig" "$R/govern.json.sig" "$R/$1/govern.json" "$R/govern.json" > "$R/request.txt"
    OUT=$(cd "$R" && timeout 60 "$NAAB" run p.naab 2>&1 </dev/null); RC=$?
}
rcfg '"vault/"' '"NP_OTHER","NP_ONE"' > "$R/plain/govern.json"; sign "$R/plain"
rcfg '"vault/","*.key"' '"NP_OTHER","NP_ONE"' > "$R/star/govern.json"; cp "$R/plain/govern.json.sig" "$R/star/govern.json.sig" 2>/dev/null
swap_to plain; PO="$OUT"; PR="$RC"
swap_to star
if swap_unread "$PO"; then skip "NP-06" "the changed file was not read here"
elif [ "$PR" = 3 ] && grep -q '^SWAPPED true' <<<"$PO" && ! grep -q '^THEN' <<<"$PO" &&
     [ "$RC" = 0 ] && grep -q '^THEN TOK-ONE' <<<"$OUT" && grep -q 'Reload failed: it has a line' <<<"$OUT" && grep -qF '"*.key" would cover nothing' <<<"$OUT"; then
    pass "NP-06" "a change that holds a pattern is not taken while the program runs (c: without it, it is)"
else fail "NP-06" "the change was taken, or the control was not" "plain exit $PR, pattern exit $RC"$'\n'"$(grep -E '^(FIRST|SWAPPED|THEN)|Reload|nothing' <<<"$PO"$'\n---\n'"$OUT")"; fi

rm -rf "${NAAB_TRUST_STORE_DIR:?}"/*   # no key from here on, so files need no signature

# --- NP-07 ------------------------------------------------------------------
C="$W/c"; mkdir -p "$C/base/tests" "$C/patched/tests"
printf 'fn add(a: int, b: int) -> int {\n    return a + b\n}\nmain {\n    print("RAN " + string(add(1, 2)))\n}\n' > "$C/p.naab"
echo 'x = 1' > "$C/x.py"; echo t > "$C/base/tests/t"; echo t > "$C/patched/tests/t"; echo '{}' > "$C/tel.jsonl"; printf 'Never use `evil()`.\n' > "$C/CLAUDE.md"
ccfg() { printf '{"mode":"enforce",%s"contracts":{"functions":{"add":{"ensures":"result == a + b"}}},"patch_check":{"protected_paths":["%s"]}}' "${2:-}" "$1"; }
ccfg 'src/' > "$C/old.json"
commands() {
    cat <<'E'
lint|G lint p.naab
check|G check --language python --file x.py
check, rules as text|G check --language python --file x.py --config-string @CONFIG
ratchet|G ratchet --ratchet-only old.json govern.json
ratchet, old|G ratchet --ratchet-only govern.json old.json
diff|G diff old.json govern.json
diff, old|G diff govern.json old.json
contracts|G contracts p.naab
taint|G taint p.naab
explain|G explain p.naab --no-model
patch-check|G patch-check base patched --config govern.json
context|G context file:CLAUDE.md
context lang|G context lang:python
heal|G heal tel.jsonl --config govern.json
run --lint-only|N run --lint-only p.naab
build|N build p.naab -o out.app
mcp|N mcp
sign|N --sign-governance
attest|N --attest
E
}
one_command() {  # one_command CONFIG WORDS... -> "exit says"
    local d="$W/c$RANDOM$RANDOM" o rc b; cp -r "$C" "$d"; printf '%s' "$1" > "$d/govern.json"; shift
    b="$NAAB"; [ "$1" = G ] && b="$GOV"; shift
    set -- "${@/@CONFIG/$(cat "$d/govern.json")}"
    o=$(cd "$d" && timeout 60 "$b" "$@" 2>&1 </dev/null); rc=$?
    grep -qF '"src/*" would cover nothing' <<<"$o" && echo "$rc yes" || echo "$rc no"
}
bad=""; n=0
while IFS='|' read -r name words; do
    n=$((n+1)); more=""
    case "$name" in context*) more='"project_context":{"enabled":true},' ;; esac
    # shellcheck disable=SC2086
    star="$(one_command "$(ccfg 'src/*' "$more")" $words)"
    # shellcheck disable=SC2086
    plain="$(one_command "$(ccfg 'src/' "$more")" $words)"
    if [ -n "$WIN" ] && { [ "$name" = mcp ] || [ "$name" = contracts ]; }; then continue; fi   # neither runs there
    [ "$star" = "4 yes" ] && [ "${plain#* }" = no ] && [ "${plain% *}" != 4 ] || bad+="$name: pattern $star, name $plain"$'\n'
done < <(commands)
[ -z "$bad" ] && pass "NP-07" "$n commands that load the rules say it and end with 4 (c: none does for a name)" \
              || fail "NP-07" "a command took the pattern, or stops at a name" "$bad"

# --- NP-08 ------------------------------------------------------------------
role() { printf ',"agents":{"w":{"provider":"gemini","model":"m","api_key_env":"NP_KEY","api_base":"http://127.0.0.1:%s","blocked_paths":[%s]}}' "${STUB_PORT:-1}" "$1"; }
bad=""; n=0
while IFS='|' read -r entry want; do
    [ -n "$entry" ] || continue
    n=$((n+1))
    at ran.naab "$(fs '"blocked_paths":[]' "$(role "\"$entry\"")")"
    line=$(grep -F -- "- agents.w.blocked_paths: \"$entry\" covers no file, only what the agent writes. " <<<"$OUT")
    { [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT" && grep -qE -- "$want" <<<"$line"; } || bad+="$entry: exit $RC, $line"$'\n'
done <<E
secrets/*|writes\. Write "secrets/": it covers everything in that folder and the same replies\.\$
*.key|files: .*ending cannot be blocked today.* For the replies: write "\.key", which is found in the same ones\.\$
/home/*/.ssh|files: .*Write each path in full.* For the replies: write "/\.ssh", which blocks more of them than this line did\.\$
~/.ssh|files: write out the path of your home folder, such as "$HOME_EX/\.ssh"\. For the replies: write "\.ssh", which blocks more of them than this line did\.\$
?erver.key|For the replies: write "erver\.key", which blocks more of them than this line did\.\$
*|Write "\." for .* For the replies no other line says the same\.\$
c++/*|For the replies: write "c\+\+/", which is looked for as it is written\.\$
E
[ -z "$bad" ] && [ "$n" = 7 ] && pass "NP-08" "a role's pattern: one line for the files and one for the replies, and whether it blocks more" \
              || fail "NP-08" "the two lines are not the ones expected (of $n)" "$bad"

# --- NP-12 ------------------------------------------------------------------
bad=""; n=0
while IFS='|' read -r list entry want; do
    [ -n "$list" ] || continue
    n=$((n+1)); role=""
    case "$list" in
        *_read|*_write|*_vars|*_prefixes) at ran.naab "$(vars "\"$list\":[\"$entry\"]")"; key="capabilities.env_vars.$list" ;;
        files) at ran.naab "{\"mode\":\"enforce\",\"app\":{\"files\":[\"$entry\"]}}"; key="app.files" ;;
        role) at ran.naab "$(fs '"blocked_paths":[]' "$(role "\"$entry\"")")"; key="agents.w.blocked_paths"; role=1 ;;
        *) at ran.naab "$(fs "\"$list\":[\"$entry\"]")"; key="capabilities.filesystem.$list" ;;
    esac
    says="would cover nothing: "; [ -z "$role" ] || says="covers no file, only what the agent writes. "
    line=$(grep -F -- "- $key: \"$entry\" $says" <<<"$OUT")
    { [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT" && grep -qE -- "$want" <<<"$line"; } || bad+="$key $entry: exit $RC, $line"$'\n'
done <<E
blocked_paths|\$HOME/.ssh|no variable is filled in here\. Write out the path that \\\$HOME stands for, such as "$HOME_EX/\.ssh"\.\$
blocked_paths|\${HOME}/notes.txt|path that \\\$\{HOME\} stands for, such as "$HOME_EX/notes\.txt"\.\$
blocked_paths|\$HOME|such as "$HOME_EX"\.\$
blocked_paths|%USERPROFILE%/Desktop|path that %USERPROFILE% stands for, such as "$HOME_EX/Desktop"\.\$
blocked_paths|\$env:TEMP/x|path that \\\$env:TEMP stands for, such as "$HOME_EX/folder/x"\.\$
allowed_paths|\$PROJECT/src|path that \\\$PROJECT stands for
blocked_paths|\$HOME/keys/*|stands for; and a path .* Write "$HOME_EX/keys/" for everything in that folder\.\$
blocked_paths|b.key |the spaces around a name are part of it here\. Write "b\.key"\.\$
blocked_paths| vault/|Write "vault/"\.\$
blocked_paths|   |it holds only spaces\.\$
blocked_paths|*.key |A file ending cannot be blocked today
files|gone/ |Write "gone/"\.\$
blocked_read|\$NP_ONE|write the name as it is, without the signs around it: "NP_ONE"\.\$
allowed_read|\${NP_ONE}|without the signs around it: "NP_ONE"\.\$
blocked_write|%NP_ONE%|without the signs around it: "NP_ONE"\.\$
blocked_subprocess_vars|\$env:NP_ONE|without the signs around it: "NP_ONE"\.\$
blocked_read|NP_ONE |spaces around a name are part of it here\. Write "NP_ONE"\.\$
role|\$HOME/.ssh|For the files: no variable .* such as "$HOME_EX/\.ssh"\. For the replies: write "\.ssh", which blocks more
role|b.key |Write "b\.key", which blocks more of the replies than this line did\.\$
E
# What it advises holds, and each such name covered nothing: the file is read without a rule.
bad+="$(holds "$NATIVE_HOME/.ssh/id" '$HOME/.ssh' "$NATIVE_HOME/.ssh")"
if [ -z "$WIN" ]; then bad+="$(holds a.key 'a.key ' 'a.key')"
else export NP_FILE=a.key; at read.naab "$(fs '"blocked_paths":["a.key "]')"; [ "$RC" = 3 ] && ! grep -q TOK <<<"$OUT" || bad+="a.key with a space at its end, which is a.key on Windows: exit $RC"$'\n'; fi
at var.naab "$(vars '"blocked_read":["$NP_ONE"]')"; [ "$RC" = 4 ] && ! grep -q TOK <<<"$OUT" || bad+=" \$NP_ONE: exit $RC"
if [ -z "$bad" ] && [ "$n" = 19 ]; then pass "NP-12" "$n names with a shell variable or spaces around them are refused, each with what to write"
else fail "NP-12" "such a name was taken, or the advice is not the one expected (of $n)" "$bad"; fi
bad=""
for e in '$id' 'routes/$id/page.ts' '$id/x' 'my notes/a b.txt' 'a$HOME' 'x/$HOME/y' '100%' '%d' '$' '$HOMEwork'; do
    at ran.naab "$(fs "\"blocked_paths\":[\"$e\"]")"; grep -q '^RAN' <<<"$OUT" || bad+="$e: exit $RC"$'\n'
done
if [ -z "$WIN" ]; then
    mkdir -p "$P/\$REAL"; echo TOK-DOLLAR > "$P/\$REAL/f"; echo TOK-SPACE > "$P/end "
    for e in '$REAL/f' 'end '; do
        export NP_FILE="$e"; at read.naab "$(fs "\"blocked_paths\":[\"$e\"]")"; [ "$RC" = 3 ] && ! grep -q TOK <<<"$OUT" || bad+="$e, which is there: exit $RC"$'\n'
    done
    rm -rf "$P/\$REAL" "$P/end "
fi
[ -z "$bad" ] && pass "NP-12c" "CONTROL: a \$ or a space inside a name, and such a name that is there, are names" || fail "NP-12c" "a name was refused" "$bad$OUT"

# --- NP-09 ------------------------------------------------------------------
if [ -n "$WIN" ]; then skip "NP-09" "the stand-in model does not run there (stub_platform.sh)"; else
cat > "$W/fx.json" <<'E'
{"routes": {
  "SAY-KEY":    {"responses": [{"content": "Open the file server.key now.", "input_tokens": 9, "output_tokens": 9}]},
  "SAY-VAULT":  {"responses": [{"content": "Look into vault/deep/s.txt please.", "input_tokens": 9, "output_tokens": 9}]},
  "SAY-TILDE":  {"responses": [{"content": "Run cat ~/.ssh/id for it.", "input_tokens": 9, "output_tokens": 9}]},
  "SAY-OTHER":  {"responses": [{"content": "Run cat /home/ann/.ssh/id for it.", "input_tokens": 9, "output_tokens": 9}]}},
 "responses": [{"content": "Nothing of that kind here.", "input_tokens": 9, "output_tokens": 9}]}
E
cat > "$P/send.naab" <<'E'
use agent
use env
main {
    let h = agent.create("w")
    let r = agent.send(h, env.get("NP_SAY"))
    print("REPLY " + r["content"])
}
E
export NP_KEY="not-a-key"
mkdir -p "$W/stub"
if ! start_stub "$W/fx.json" "$W/stub"; then skip "NP-09" "the stand-in model did not start"; else
    # said SAY ENTRY -> shown | refused | exit N
    said() {
        NP_SAY="$1" at send.naab "$(fs '"blocked_paths":[]' "$(role "$2")")"
        if grep -q '^REPLY' <<<"$OUT"; then echo shown
        elif grep -q 'references a blocked path' <<<"$OUT"; then echo refused
        else echo "exit $RC"; fi
    }
    bad=""
    see() { local got; got="$(said "$1" "$2")"; [ "$got" = "$3" ] || bad+="$1 under $2: $got, not $3"$'\n'; }
    see SAY-KEY '"other"' shown;  see SAY-VAULT '"other"' shown; see SAY-TILDE '"other"' shown; see SAY-OTHER '"other"' shown
    for e in '".key"' '"vault/"' '".ssh"' '"/.ssh"'; do see SAY-NOTHING "$e" shown; done
    see SAY-KEY '".key"' refused; see SAY-VAULT '"vault/"' refused; see SAY-TILDE '".ssh"' refused
    see SAY-TILDE '"/.ssh"' refused; see SAY-OTHER '"/.ssh"' refused
    if [ -z "$WIN" ]; then   # the old lines, where a file is really called that
        echo x > "$P/*.key"; echo x > "$P/vault/*"; mkdir -p "$P/~/.ssh"
        see SAY-KEY '"*.key"' refused; see SAY-VAULT '"vault/*"' refused; see SAY-TILDE '"~/.ssh"' refused; see SAY-OTHER '"~/.ssh"' shown
        rm -rf "${P:?}/*.key" "${P:?}/vault/*" "${P:?}/~"
    fi
    export NP_FILE=vault/deep/s.txt
    printf '%s' "$(fs '"blocked_paths":[]' "$(role '"vault/"')")" > "$P/govern.json"
    OUT=$(cd "$P" && "$NAAB" run --agent-id w read.naab 2>&1 </dev/null); RC=$?
    [ "$RC" = 3 ] && ! grep -q TOK <<<"$OUT" || bad+="vault/ does not hold the file for the role (exit $RC)"$'\n'
    stop_stub
    [ -z "$bad" ] && pass "NP-09" "the advised lines refuse the replies the old ones did, and vault/ the file too (c: other replies are shown)" \
                  || fail "NP-09" "a reply is shown that was refused before, or a control is refused" "$bad"
fi; fi

# --- NP-10 ------------------------------------------------------------------
python3 - "$ROOT" > "$W/shipped.out" <<'PY'
import json, os, subprocess, sys
root = sys.argv[1]
names = {"allowed_paths", "blocked_paths", "protected_paths", "test_paths", "watch_files", "ignore_files",
         "blocked_read", "allowed_read", "blocked_write", "allowed_write",
         "blocked_subprocess_vars", "allowed_subprocess_vars", "blocked_subprocess_prefixes"}
seen = lists = 0
def walk(node, path, file):
    global lists
    if isinstance(node, dict):
        for k, v in node.items():
            if (k in names or path[-1:] == ["app"] and k == "files") and isinstance(v, (list, str)):
                lists += 1
                for e in ([v] if isinstance(v, str) else v):
                    if isinstance(e, str) and ("*" in e or "?" in e or e == "~" or e.startswith(("~/", "~\\"))):
                        print("PATTERN", file, ".".join(path + [k]), e)
            walk(v, path + [k], file)
    elif isinstance(node, list):
        for v in node:
            walk(v, path, file)
for d, dirs, files in os.walk(root):
    rel = os.path.relpath(d, root)
    dirs[:] = [x for x in dirs if x not in (".git", "node_modules", "external", ".cache", "__pycache__") and not x.startswith("build")]
    for f in files:
        if f.endswith(".json"):
            try:
                with open(os.path.join(d, f), encoding="utf-8") as h:
                    doc = json.load(h)
            except (ValueError, OSError, RecursionError):
                continue
            seen += 1
            walk(doc, [], os.path.join(rel, f))
print("SEEN", seen, lists)
PY
read -r _ files lists < <(grep '^SEEN' "$W/shipped.out" | tr -d '\r')
bad="$(grep '^PATTERN' "$W/shipped.out" | head -5)"
for preset in relaxed standard strict paranoid; do
    d="$W/init_$preset"; mkdir -p "$d"
    (cd "$d" && "$NAAB" init --governance-preset "$preset" >/dev/null 2>&1 </dev/null)
    printf 'main {\n    print("RAN")\n}\n' > "$d/p.naab"
    o=$(cd "$d" && NAAB_SIGNING_KEY="$K" "$NAAB" run p.naab 2>&1 </dev/null); [ -f "$d/govern.json" ] && grep -q '^RAN' <<<"$o" || bad+=$'\n'"init $preset does not load"
done
if [ -z "$bad" ] && [ "${files:-0}" -gt 100 ] && [ "${lists:-0}" -gt 50 ]; then pass "NP-10" "no pattern in the $lists such lists of $files JSON files here, and every init preset loads"
else fail "NP-10" "this repository or init holds a pattern (read $files files, $lists lists)" "$bad"; fi

# --- NP-11 ------------------------------------------------------------------
if [ -n "$WIN" ]; then skip "NP-11" "no file can have such a name on Windows"; else
    A="$W/a"; mkdir -p "$A" "$W/elsewhere"; printf 'main {\n    print("RAN")\n}\n' > "$A/p.naab"
    printf '%s' "$(fs '"blocked_paths":["o*d.txt"]')" > "$A/govern.json"
    o=$(cd "$A" && "$NAAB" build p.naab -o ../one 2>&1 </dev/null); without=$?
    echo x > "$A/o*d.txt"
    o2=$(cd "$A" && "$NAAB" build p.naab -o ../one 2>&1 </dev/null); with=$?
    o3=$(cd "$W/elsewhere" && ../one 2>&1 </dev/null); ran=$?
    if [ "$without" != 0 ] && grep -qF '"o*d.txt" would cover nothing' <<<"$o" && [ "$with" = 0 ] && [ "$ran" = 0 ] && grep -q '^RAN' <<<"$o3"; then
        pass "NP-11" "an app starts where its author's o*d.txt is not (c: build refuses it as a pattern)"
    else fail "NP-11" "the app does not start elsewhere, or build takes a pattern" "build without the file $without, with it $with, app $ran"$'\n'"$o3$o2"; fi
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]

# Kill table (observed 2027-01-01; each fault alone, in a program of its own):
#   the check not made                              -> NP-00..NP-08, NP-11
#   a list left out of it, each of the 16           -> NP-00 (most NP-01 too; a
#                                                      role's blocked ones NP-08)
#   only a '*' counts, not a '?'                    -> NP-01
#   a '~/' does not count                           -> NP-01 NP-02 NP-03 NP-08
#   a file really called that is refused too        -> NP-05 NP-09 NP-11
#   ... or looked for in another folder             -> NP-05 NP-09 NP-11
#   an app's own rules judged again where it runs   -> NP-11
#   a parent file not judged                        -> NP-04
#   a changed file not judged                       -> NP-06 NP-07
#   rules given as text not judged                  -> NP-07
#   only the first line named                       -> NP-03
#   the file they are in not named                  -> NP-04
#   a role's line worded as any other               -> NP-08
#   ... "the same replies" said where it is not so  -> NP-08
#   ... the first part of the pattern, not the last -> NP-08
#   a file ending not mentioned                     -> NP-01 NP-08
#   a folder advised where only files are read      -> NP-01
#   a folder advised for "*.key"                    -> NP-01 NP-08
#   blocked_subprocess_prefixes without its limit   -> NP-01
# The same day (A419):
#   a "$HOME" or "%X%" in front does not count      -> NP-12
#   a "$id" counts too                              -> NP-12c
#   spaces around a name do not count               -> NP-12
#   "$NAME" taken for a variable's name             -> NP-12
#   a role's line worded as any other               -> NP-08 NP-12
#   a name that is really there is refused too      -> NP-05 NP-09 NP-11 NP-12c
