#!/usr/bin/env bash
# A banned name or command in any fixed spelling its language reads (the
# playbook's X19-X23, X28; the owner's decision of 2026-12-22: "every fixed
# spelling"). The lists compared text, and the language reads many texts as one
# name: `import oſ` imports os, `e\cho  x` runs `echo x`.
#
# Every spelling is first RUN with no ban, and must do what the plain spelling
# does -- an arm whose spelling the language does not read that way would prove
# nothing. Then the ban must refuse it. A language with no executor here is
# UNMEASURABLE; csharp, rust and julia are asked through naab-gov check, with
# what the language reads taken from its own definition.
#
#   BS-P  Python: NFKC letters, a CRLF continuation, a space before `(`, a
#         comment that ends the line before `.`; BS-P7 the continuation under
#         a built-in check (dangerous_calls), which reads the same joined text
#   BS-J  JavaScript: \u0054 and \u{54} in a name, a comment around `.`
#   BS-R  Ruby "#$g", "#@x"; BS-H PHP "$g", "$g[k]", "$o->p"
#   BS-C  C++ `std :: getenv`, a comment there, a CRLF continuation
#   BS-S  shell: spaces, tabs, a backslash, quotes, $'...', a joined line, a
#         brace word -- under banned_commands and blocked_commands, in a block
#         and in process.run; a quoted command name under banned_functions
#   BS-O  what an ordinary program writes is not refused: longer names, other
#         commands, a banned name as data
#   BS-L  limits, pinned: a spelling that depends on a value (`x$EMPTY`,
#         `${X:-x}`) runs
#   BS-N  a NAAb list: a name inside a NAAb string is data (X28), inside ${}
#         it is code; a banned command inside a string is still refused
#   BS-T  the NFKC table holds every character this Python folds to a name
#
# Kill table (observed 2026-12-22: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   NFKC: the 2-, 3-, 4-byte letters not folded        P1 | P2 | P3
#   JavaScript's escapes in a name not decoded         J1 J2 K2
#   a variable in a string is text                     R1 H1 K5
#   NAAb's list reads strings; and not even ${}        N1 N4 | N3
#   ... and banned_commands does not read them         N5
#   names not read in their plain spelling             P6 J3 C1 C2 S14 K1
#   banned_functions likewise                          P4 S12 S13
#   banned_commands likewise                           S2 S3 S4 S5 S6 S8 S10 Q4
#   blocked_commands likewise, in a block              B2 B3 B4 B5 B6 B8 B10
#   blocked_commands likewise, on a command line       Q5
#   plain names read from text with its lines joined   P6
#   comments kept; `::` ignored; `name (` kept         P6 J3 C2 | C1 C2 K1 | P4
#   quotes; tabs; a run of spaces; backslashes kept    S6 B6 | S3 B3 |
#                                                      S2 B2 S10 B10 Q2 | S4 B4 S5 B5 Q3
#   escapes in another language's string; in $'...'    Q4 | S8 B8
#   a quoted argument read as a command name           O11 O12
#   ... and a variable in it dropped                   S14
#   a CRLF continuation not joined for the names AND
#     for the checks; for the checks alone             P5 C3 | P7
#   A CRLF continuation not joined for the names alone passes here (the checks'
#   join covers it) and fails code_spelling_test.cpp PlainNames.
# Red first (observed, master 447b4676): 41 arms fail; every control passes.
#
# Usage: test_ban_spellings.sh [naab-lang [naab-gov]]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { printf '%s/%s' "$(cd "$(dirname "$1")" && pwd)" "$(basename "$1")"; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"; GOV="$(abs "${2:-$(dirname "$NAAB")/naab-gov}")"
source "$ROOT/tests/helpers/trust_setup.sh"; isolate_trust_store
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_bs_XXXXXX"); trap 'rm -rf "$W"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -5 | sed 's/^/       -> /'; }
has() { grep -qF -- "$1" <<<"$OUT"; }
for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done
BASE='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"runtime":{"memory_limit":1024}'
SEEN="|"

# prog TEXT -- the program under test; run BAN -> RC, OUT. BAN is the inside of
# languages.per_language, `caps:` and the inside of capabilities.shell, or
# `top:` and a whole section.
N=0
prog() { N=$((N+1)); D="$W/$N"; mkdir -p "$D"; printf '%s' "$1" > "$D/p.naab"; }
run() { case "$1" in top:*) printf '{%s,"capabilities":{"shell":{"enabled":true}},%s}\n' "$BASE" "${1#top:}";; caps:*) printf '{%s,"capabilities":{"shell":{"enabled":true,%s}}}\n' "$BASE" "${1#caps:}";;
          *) printf '{%s,"capabilities":{"shell":{"enabled":true}},"languages":{"per_language":{%s}}}\n' "$BASE" "$1";; esac > "$D/govern.json"
        RC=0; OUT=$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1) || RC=$?; }
# It ran: its own output, not a refusal that quotes the entry.
ran() { grep -qE '^(R=.*)?SAME_NAME' <<<"$OUT"; }
free() { run ''; [ "$RC" = 0 ] && ran; }
block() { printf 'main {\n    let r = <<%s\n%s\n>>\n    print("R=" + string(r))\n}\n' "$1" "$2"; }
refuse() {  # ID LANG BAN CODE DESC
    prog "$(block "$2" "$4")"
    if ! free; then
        if [ "${SEEN#*|$2|}" = "$SEEN" ]; then unm "$1" "$5: $2 does not run it here: $(grep -vE 'OS conf|Loaded' <<<"$OUT" | head -2 | tr '\n' ' ' | cut -c1-140)"
        else fail "$1" "$2 does not read it as the same name, so the arm proves nothing: $5" "$OUT"; fi
        return; fi
    SEEN="$SEEN$2|"
    run "$3"
    if [ "$RC" = 3 ] && ! ran && grep -qE "Rule: (languages.per_language|capabilities.shell.blocked|restrictions.dangerous_calls)" <<<"$OUT"; then pass "$1" "$5"
    else fail "$1" "runs under the ban: $5 (rc=$RC)" "$OUT"; fi; }
allow() {   # ID LANG BAN CODE DESC
    prog "$(block "$2" "$4")"
    if ! free; then unm "$1" "$5: $2 does not run it here"; return; fi
    run "$3"
    if [ "$RC" = 0 ] && ran; then pass "$1" "$5"; else fail "$1" "refused: $5 (rc=$RC)" "$OUT"; fi; }
CR=$'\r'

G='"python":{"banned_globals":["os","SECRET_G"],"banned_functions":["sorted("],"banned_namespaces":["os.path"]}'
Y='__import__("sys").byteorder and "SAME_NAME"'
refuse BS-P0 python "$G" $'import os\nos.sep and "SAME_NAME"' "CONTROL import os"
refuse BS-P1 python "$G" $'import o\xc5\xbf\n'"$Y" "import o + long s"
refuse BS-P2 python "$G" $'import \xe2\x84\xb4s\n'"$Y" "import + script small o"
refuse BS-P3 python "$G" $'import \xf0\x9d\x95\xa0\xf0\x9d\x95\xa4\n'"$Y" "double-struck letters"
refuse BS-P4 python '"python":{"banned_functions":["sorted("]}' $'"SAME_NAME" if sorted ([1]) else 0' "a space before the parenthesis"
refuse BS-P5 python '"python":{"banned_namespaces":["os.path"]}' $'import os\nx = os\\\r\n.path.sep\n"SAME_NAME" if x else 0' "a continuation with CRLF"
refuse BS-P6 python '"python":{"banned_namespaces":["os.path"]}' $'import os\nx = (os # c\n .path.sep)\n"SAME_NAME" if x else 0' "a comment before the dot"
refuse BS-P7 python 'top:"restrictions":{"dangerous_calls":{"enabled":true,"level":"hard"}}' $'import os\nr = os\\\r\n.system("true")\n"SAME_NAME"' "a CRLF continuation, under a built-in check"
allow  BS-O1 python "$G" $'osmosis = 1; soss = 2\n"SAME_NAME" if osmosis else 0' "longer names"
allow  BS-O2 python "$G" $'d = "os and os.path and sorted (x)"\n"SAME_NAME" if d else 0' "a banned name as data"
allow  BS-O3 python "$G" $'x = "\xc2\xba"; n\xc2\xba = 1\n"SAME_NAME"' "a folded character in another name"

J='"javascript":{"banned_globals":["globalThis"],"banned_namespaces":["Math.max"]}'
refuse BS-J0 javascript "$J" 'typeof globalThis === "object" ? "SAME_NAME" : 0' "CONTROL globalThis"
refuse BS-J1 javascript "$J" 'typeof global\u0054his === "object" ? "SAME_NAME" : 0' '\u0054 in a name'
refuse BS-J2 javascript "$J" 'typeof global\u{54}his === "object" ? "SAME_NAME" : 0' '\u{54} in a name'
refuse BS-J3 javascript "$J" 'Math /* c */ . /* d */ max(1, 2) === 2 ? "SAME_NAME" : 0' "comments around the dot"
allow  BS-O4 javascript "$J" '"\\u0067lobalThis globalThis".length > 3 ? "SAME_NAME" : 0' "the name in a string"

RB='"ruby":{"banned_globals":["$PROGRAM_NAME","@bs_x"]}'
refuse BS-R0 ruby "$RB" 'puts "SAME_NAME" if $PROGRAM_NAME; "SAME_NAME"' "CONTROL a bare global"
refuse BS-R1 ruby "$RB" 's = "a#$PROGRAM_NAME b"; s.length > 3 ? "SAME_NAME" : 0' '"#$g"'
refuse BS-R2 ruby "$RB" '@bs_x = 7 unless false; "#@bs_x" == "7" ? "SAME_NAME" : 0' '"#@x" (its assignment is a name too)'
allow  BS-O5 ruby "$RB" "s = '#\$PROGRAM_NAME'; s.length > 3 ? \"SAME_NAME\" : 0" "single quotes interpolate nothing"
allow  BS-O6 ruby "$RB" 's = "\#$PROGRAM_NAME"; s.length > 3 ? "SAME_NAME" : 0' 'an escaped "\#$g"'

PH='"php":{"banned_globals":["$_SERVER"]}'
refuse BS-H0 php "$PH" 'if ($_SERVER) { echo "SAME_NAME"; }' "CONTROL a bare variable"
refuse BS-H1 php "$PH" '$s = "a $_SERVER[argc] b"; if (strlen($s) > 4) { echo "SAME_NAME"; }' '"$g[k]"'
allow  BS-O7 php "$PH" "\$s = 'a \$_SERVER[argc] b'; if (strlen(\$s) > 4) { echo \"SAME_NAME\"; }" "single quotes interpolate nothing"
allow  BS-O8 php "$PH" '$s = "a \$_SERVER $5 b"; if (strlen($s) > 4) { echo "SAME_NAME"; }' 'an escaped "\$g", a price'

CP='"cpp":{"banned_namespaces":["std::getenv"]}'
cpp() { printf '#include <cstdlib>\n#include <iostream>\nint main() { std::cout << (%s("PATH") ? "SAME_NAME" : "no"); }' "$1"; }
refuse BS-C0 cpp "$CP" "$(cpp 'std::getenv')" "CONTROL std::getenv"
refuse BS-C1 cpp "$CP" "$(cpp 'std :: getenv')" "spaces around ::"
refuse BS-C2 cpp "$CP" "$(cpp 'std/* c */::/* d */getenv')" "comments around ::"
refuse BS-C3 cpp "$CP" "$(cpp "std::get\\$CR"$'\n'"env")" "a CRLF continuation inside the name"
allow  BS-O9 cpp "$CP" "$(printf '#include <iostream>\nint main() { std :: cout << "SAME_NAME std::getenv"; }')" "another name, and this one as text"

SH='"shell":{"banned_commands":["echo SAME_NAME"]}'; SB='caps:"blocked_commands":["echo SAME_NAME"]'
i=0
while IFS= read -r c; do i=$((i+1)); c=${c//<TAB>/$'\t'}; c=${c//<NL>/$'\n'}
    refuse "BS-S$i" sh "$SH" "$c" "banned_commands:  ${c//$'\n'/ / }"
    refuse "BS-B$i" sh "$SB" "$c" "blocked_commands: ${c//$'\n'/ / }"
done <<'LIST'
echo SAME_NAME
echo  SAME_NAME
echo<TAB>SAME_NAME
e\cho SAME_NAME
echo \SAME_NAME
'echo' "SAME_NAME"
ec""ho SAME_''NAME
echo $'SAME\x5fNAME'
echo \<NL>SAME_NAME
sh -c "echo  SAME_NAME"
LIST
if bash -c '[ "$(sh -c "echo {a,b}")" = "a b" ]' 2>/dev/null; then refuse BS-S11 sh "$SH" '{echo,SAME_NAME}' "banned_commands: a brace word"
else unm BS-S11 "this sh expands no braces"; fi
allow BS-O10 sh "$SH" 'echo SAME_NAMES; printf "SAME_NAME echo"' "a longer word, and the words the other way round" 
SHF='"shell":{"banned_functions":["eval"]}'
refuse BS-S12 sh "$SHF" "'eval' 'echo SAME_NAME'" "banned_functions: a quoted command name"
refuse BS-S13 sh "$SHF" 'true && e\val "echo SAME_NAME"' "banned_functions: a backslash in one"
refuse BS-S14 sh '"shell":{"banned_globals":["BS_G"]}' 'echo "SAME_NAME$BS_G"' 'banned_globals: a variable in a string'
allow  BS-O12 sh '"shell":{"banned_globals":["BS_G"]}' "echo 'SAME_NAME \$BS_G'" "banned_globals: single quotes hold text"
allow  BS-O11 sh "$SHF" 'echo "eval SAME_NAME"; echo "eval"' "banned_functions: the name as an argument"
prun() { prog "$(printf 'use process\nmain {\n    let r = process.run(%s"-c", "%s"])\n    print("R=" + r["stdout"])\n}\n' "${3:-\"sh\", [}" "$2")"
         if ! free; then unm "$1" "process.run cannot start sh here"; return; fi
         run 'caps:"blocked_commands":["echo SAME_NAME"]'
         if [ "$RC" = 3 ] && has "blocked_commands"; then pass "$1" "process.run: $2"; else fail "$1" "process.run ran it: $2 (rc=$RC)" "$OUT"; fi; }
prun BS-Q1 'echo SAME_NAME'; prun BS-Q2 'echo  SAME_NAME'; prun BS-Q3 'e\\cho SAME_NAME'
# Behind `env` the code is not recognised as a shell's, so only the check of the
# command line can refuse it; Q2 and Q3 are refused by the check of the code.
prun BS-Q5 'e\\cho SAME_NAME' '"env", ["sh", '
# os.popen() is cmd.exe on Windows, where a tab does not end `echo`.
if case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) true ;; *) false ;; esac; then unm BS-Q4 "os.popen() does not start sh here"
else refuse BS-Q4 python '"python":{"banned_commands":["echo SAME_NAME"]}' $'import os\nos.popen("echo\\tSAME_NAME").read().strip()' "a command inside another language's string"; fi

lim() { prog "$(block sh "$2")"; if ! free; then unm "$1" "sh does not run it"; return; fi; run "$SH"
        if [ "$RC" = 0 ] && ran; then pass "$1" "LIMIT $2 runs: what it is depends on a value"; else fail "$1" "the documented limit changed: $2 (rc=$RC)" "$OUT"; fi; }
lim BS-L1 'echo SAME_NAME$NAAB_EMPTY'; lim BS-L2 '${NAAB_X:-echo} SAME_NAME'

naab() {  # ID WANT LIST PROGRAM DESC
    prog "$4"; run ''; if [ "$RC" != 0 ] || ! has "RAN"; then fail "$1" "the program does not run free: $5" "$OUT"; return; fi
    run "\"naab\":{$3}"
    if [ "$2" = run ] && [ "$RC" = 0 ] && has "RAN"; then pass "$1" "$5"
    elif [ "$2" = refuse ] && [ "$RC" = 3 ] && ! has "RAN" && has "per_language"; then pass "$1" "$5"
    else fail "$1" "wanted $2: $5 (rc=$RC)" "$OUT"; fi; }
naab BS-N1 run '"banned_keywords":["while"]' $'main {\n    print("RAN, wait a while")\n}\n' "a banned keyword as text"
naab BS-N2 refuse '"banned_keywords":["while"]' $'main {\n    let i = 0\n    while i < 1 { i = i + 1 }\n    print("RAN")\n}\n' "the keyword itself"
naab BS-N3 refuse '"banned_functions":["len("]' $'main {\n    print("RAN ${len("abc")}")\n}\n' 'a banned call inside ${}'
naab BS-N4 run '"banned_functions":["len("]' $'main {\n    print("RAN len(")\n}\n' "a banned call as text"
naab BS-N5 refuse '"banned_commands":["echo SAME_NAME"]' $'use process\nmain {\n    let r = process.run("sh", ["-c", "echo SAME_NAME"])\n    print("RAN")\n}\n' "a banned command inside a string"

chk() {  # ID LANG BAN CODE WANT DESC -- languages with no executor here
    printf '{%s,"languages":{"per_language":{%s}}}\n' "$BASE" "$3" > "$W/chk.json"
    RC=0; OUT=$(printf '%s\n' "$4" | "$GOV" check --language "$2" --config "$W/chk.json" 2>&1) || RC=$?
    local got=pass; has "per_language" && got=refuse
    if [ $got = "$5" ]; then pass "$1" "$2: $6"; else fail "$1" "$2: wanted $5: $6 (rc=$RC)" "$OUT"; fi; }
chk BS-K0 rust '"rust":{"banned_namespaces":["std::env"]}' 'let v = std::env::args();' refuse "CONTROL std::env"
chk BS-K1 rust '"rust":{"banned_namespaces":["std::env"]}' 'let v = std :: env :: args();' refuse "spaces around ::"
chk BS-K2 csharp '"csharp":{"banned_globals":["Process"]}' 'var p = \u0050rocess.Start("x");' refuse '\u0050 in a name'
chk BS-K3 csharp '"csharp":{"banned_globals":["Process"]}' 'var p = "\\u0050rocess";' pass "the same characters in a string"
chk BS-K4 julia '"julia":{"banned_functions":["run("]}' 'x = "a $(run(`ls`)) b"' refuse '"$(...)" is code'
chk BS-K5 julia '"julia":{"banned_globals":["ENV"]}' 'x = "a $ENV b"' refuse '"$x" is code'
chk BS-K6 julia '"julia":{"banned_globals":["ENV"]}' 'x = "a \$ENV b"' pass 'an escaped "\$x" is text'

if python3 -c 'import unicodedata' 2>/dev/null; then
    if T=$(python3 "$ROOT/tools/nfkc_ascii_table.py" --check 2>&1); then pass BS-T "$T"
    else fail BS-T "the NFKC table lacks characters this Python folds" "$T"; fi
else unm BS-T "no python3"; fi

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
