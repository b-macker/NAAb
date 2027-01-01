#!/usr/bin/env bash
# ============================================================
# test_build_app.sh -- naab-lang build and naab-lang inspect
#
# An app is one file that holds NAAb, a program, its modules and its rules. What
# must hold: it runs what the folder ran, under the rules the folder had, and
# nothing on the machine it lands on -- an argument, a file, a folder of modules,
# a cut-off end -- makes it run under other rules or under none.
#
# Each refusal has its success beside it, through the same project. A folder run
# is `naab-lang run` in the project; an app runs in a folder that holds nothing
# of the project, with the project moved out of the way (so a file read from it
# would be missed), except where an arm puts something there.
#
#   BA-00  CONTROL: the app prints what the folder run prints, exit 0, and what
#          NAAb says is on stderr only
#   BA-01  every argument is the program's, also options the rules lock
#          (c: the folder run refuses that locked option)
#   BA-02  a govern.json with mode off in the user's folder changes nothing
#          (c: it does govern a script there)
#   BA-03  naab.toml, .naab_cache, govern.json.sig, CLAUDE.md and README.md in
#          the user's folder change nothing, and the app may write README.md
#          (c: a folder run warns of the naab.toml)
#   BA-04  stripped, cut, one byte changed, or longer: exit 4 and no output
#   BA-05  the program cannot write, append, move, delete or copy over its app,
#          from NAAb, Python or a shell, at any sandbox level (c: a neighbour and
#          a file in a subfolder can be)
#   BA-06  a parent file's ban holds, from ../shared, ~/ and an absolute path,
#          with the parent gone (c: without the parent the value is read)
#   BA-07  a module of the same name in the user's folder or in ~/.naab/modules
#          is not opened (c: a script there loads it)
#   BA-08  packed modules load where the rules allow only ./data; a path in the
#          rules is the user's folder (r: outside it is refused)
#   BA-09  modules that import each other: build stops with a run's message
#   BA-10  each thing an app cannot carry is refused by name
#   BA-11  keys: unsigned rules run where no key is trusted and are refused where
#          one is; signed rules need --unsigned
#   BA-12  no project file is opened from disk (strace; the control is that the
#          folder run opens them)
#   BA-13  nothing new is left in the user's folder or home, except the record
#          the rules ask for
#   BA-14  the same project in two folders gives the same bytes
#   BA-15  every setting that can name a file or a program is in app_settings.tsv
#   BA-16  NAAB_APP_INSPECT=1 shows and does not run, exit 5 (0 and "" run)
#   BA-17  a refusal, a throw, an error and a block whose failure the program
#          caught keep stdout the program's alone
#   BA-18  the governed examples give the same verdict, output and model requests
#          as an app and as a folder (app_parity.py; c: it sees a program that
#          prints another line, and one that sends the model another prompt)
#   BA-19  a key in the program, a module or the rules stops the build
#   BA-20  no rules, rules that refuse nothing, a project its own check refuses,
#          and an output that is not an app: no app is made
#   BA-21  the address a run record goes to is on stderr at every start, and not
#          claimed where nothing is recorded
#   BA-22  inspect: what is shown, what is not an app, no control characters, and
#          whether the NAAb inside is this one
#   BA-23  started through a link, from PATH, and in a folder it cannot write
#   BA-24  an app that cannot read itself, or whose folder is gone, runs nothing
#   BA-25  a module nothing imports is left out
#   BA-28  scores in the user's ~/.naab/calibration.json do not lift a refusal of
#          the app's rules (c: they lift the folder's), and advice on which
#          language to use is not printed among the program's output
#   BA-29  advice on how the program is written is the folder run's, not the app's
#   BA-30  an app holds the licence texts that lie beside naab-lang, and build
#          says so when there are none
#   BA-27  what is piped in reaches the program, and its exit status comes out
#   BA-26  a project made by naab-lang init builds and runs, with every preset but
#          paranoid, which asks for a signing key
#   BA-31  Windows: the app's name gets the .exe that Windows starts a file by
#   BA-32  Windows: another file put in the app's place while it starts is not taken
#          for its own (c: the same start without the exchange runs)
#   BA-33  Windows: in a folder whose name NAAb cannot spell the app runs or says
#          why, and is never naab-lang
#   BA-34  Windows: it finds its own file by a path longer than 260 letters
#   BA-35  Windows: a module on another drive than the rules stops the build, by
#          name (c: the folder run loads it)
#   BA-36  naab-lang and naab-gov find their own file, and not another of that name
#          that comes first in PATH (c: which starts when it is asked for by name)
#   BA-37  build puts an app in the place of one that is just ending (c: Windows:
#          one that runs on stays as it is, and build says so)
#
# On Windows a Python block of these rules is refused (python3 is a separate
# program there), and there is no Landlock, strace, or link and permission as on
# Linux: BA-05's Python and shell halves, BA-12, BA-17's Python block, BA-18,
# and BA-24 say UNMEASURABLE there.
#
# Kill table (31 broken builds of naab-lang, each run through this suite with
# three of the examples, 2026-12-26; the clean build passes every arm):
#   the command line without its "--"                      BA-01
#   a damaged app runs as naab-lang                        BA-04a-g BA-24
#   no checksum over the added part                        BA-04g
#   the app's file not protected                           BA-05
#   rules looked for on disk                               BA-00 to BA-28, 28 arms
#   only the first parent file found                       BA-06
#   a module on disk before the packed one                 BA-07
#   the path rules judge packed modules                    BA-00 BA-07 BA-08 and 8 more
#   relative paths from the app's folder                   BA-08
#   state kept in the current folder                       BA-05p BA-12 BA-13 BA-13c
#   naab.toml read                                         BA-03
#   the user's calibration read                            BA-28
#   errors on stdout; a Python error there; advice there   BA-17 BA-28b and 4 more; BA-17; BA-28b
#   naab-lang's path told to an app                        BA-18c
#   the scanner run in an app                              BA-12
#   ~/.naab/cache made by an app at start                  BA-13 BA-26
#   NAAB_APP_INSPECT at any value                          BA-16
#   no notice of the address; one claimed without records  BA-21; BA-21
#   an unsigned app runs where a key is trusted            BA-11
#   control characters printed                             BA-22
#   build: no memory of open modules                       BA-09
#   build: nothing refused as not carried                  BA-10 BA-10m
#   build: no key scan                                     BA-19
#   build: signed rules without --unsigned                 BA-11
#   build: any mode                                        BA-20
#   build: any output file replaced                        BA-20
#   build: the project's own check ignored                 BA-20
#   build: names that hold this machine's paths            BA-00
# Four more for BA-29 and BA-30 (2026-12-27):
#   the style advice printed in an app                     BA-29
#   the licence texts left out                             BA-30
#   the licence texts read as a program                    BA-30
#   build silent where there are none                      BA-30
# Three more turned nothing red, because the line they broke did nothing; those
# lines were removed.
# Eight in the Windows code (2026-12-28, a MinGW build under Wine, each fault
# tried by hand or by the arm named):
#   any file in its place taken for its own                BA-32
#   a name put into the code page as near as it goes       BA-33
#   a path cut at 260 letters                              BA-34
#   no .exe added                                          BA-31
#   no word about another drive                            BA-35
#   --show in text mode                                    BA-22
#   build's second reading of the rules not kept quiet; "\\" and "/" kept apart:
#   nothing red. No case that needs either was found; both are precautions
# One found by GitHub's Mac before any arm (2026-12-29): there "build" found its own
# file nowhere, for it asked /proc:
#   three places that ask the system on their own          BA-36s
#   its own file found nowhere, as there                   BA-36
# Build as it was, trying once (2027-01-01, a MinGW build under Wine): BA-37, with
# the words GitHub's machine had.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       -> /'; return 0; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/landlock.sh"
# Windows starts a file by its ending, so an app there is NAME.exe; naab-lang and
# python are Windows programs, which want paths as Windows spells them.
EXE=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=.exe; NAAB="${NAAB%.exe}.exe" ;; esac
source "$SCRIPT_DIR/../helpers/native_path.sh"
unset NAAB_APP_INSPECT NAAB_GOVERN_KEY NAAB_SIGNING_KEY 2>/dev/null || true

echo "=== naab-lang build and inspect ==="
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-build-XXXXXX")" || exit 1
trap 'chmod -R u+rwx "${W:?}" 2>/dev/null; rm -rf "${W:?}"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"

RULES='{"mode":"enforce","capabilities":{"network":false,"shell":false}}'
# project NAME [RULES] -- $W/NAME/p holding govern.json, bots/ask.naab and two modules
project() {
    local d="$W/$1/p"; mkdir -p "$d/bots" "$d/lib"
    printf '%s\n' "${2:-$RULES}" > "$d/govern.json"
    cat > "$d/lib/one.naab" <<'N'
export fn one(x) { return x + 1 }
N
    cat > "$d/lib/two.naab" <<'N'
import {one} from "./one.naab"
export fn two(x) { return one(one(x)) }
N
    cat > "$d/bots/ask.naab" <<'N'
use env
import {two} from "../lib/two.naab"
main {
    print("two: " + two(40))
    for a in env.get_args() { print("arg: " + a) }
}
N
}
# Windows ends a line with two characters; what is compared here is the words. A
# program there finds the user's folder through USERPROFILE.
plain_lines() {
    OUT="${OUT//$'\r'/}"; ERR="${ERR//$'\r'/}"
    while [ "${OUT%$'\n'}" != "$OUT" ]; do OUT="${OUT%$'\n'}"; done
}
at_home() { if [ -n "$EXE" ]; then export USERPROFILE; USERPROFILE="$(native_path "$HOME")"; fi; }
# build NAME [ARG...] -- $W/NAME/p/bots/ask.naab into $W/NAME/app -> BRC, BOUT, BERR
build() {
    local n="$1"; shift; at_home
    BOUT="$(cd "$W/$n/p" && timeout 60 "$NAAB" build bots/ask.naab -o "$W/$n/app" "$@" 2> "$W/$n/build.err" < /dev/null)"; BRC=$?
    BERR="$(cat "$W/$n/build.err")"; BOUT="${BOUT//$'\r'/}"; BERR="${BERR//$'\r'/}"
}
# away NAME -- the project moved out of reach, an empty folder $W/NAME/u made
away() { mkdir -p "$W/$1/u"; if [ -d "$W/$1/p" ]; then mv "$W/$1/p" "$W/$1/gone"; fi; }
# run_app NAME [ARG...] -- in $W/NAME/u -> OUT, ERR, RC
run_app() {
    local n="$1"; shift; away "$n"; at_home
    OUT="$(cd "$W/$n/u" && timeout 60 "$W/$n/app$EXE" "$@" 2> "$W/$n/run.err" < /dev/null)"; RC=$?
    ERR="$(cat "$W/$n/run.err")"; plain_lines
}
# run_folder NAME [ARG...] -- the project as it is -> OUT, ERR, RC
run_folder() {
    local n="$1"; shift; at_home
    OUT="$(cd "$W/$n/p" && timeout 60 "$NAAB" run -- bots/ask.naab "$@" 2> "$W/$n/run.err" < /dev/null)"; RC=$?
    ERR="$(cat "$W/$n/run.err")"; plain_lines
}
has() { grep -qF -- "$2" <<<"$1"; }

project c
MAC=""; [ "$(uname -s)" != Darwin ] || MAC=1
if [ "$(uname -s)" != Linux ] && [ -z "$EXE$MAC" ]; then
    build c
    if [ "$BRC" = 4 ] && has "$BERR" "Linux, Windows and macOS only" && [ ! -e "$W/c/app$EXE" ]; then
        pass BA-00 "elsewhere than on Linux, Windows and macOS build says so and makes nothing"
    else fail BA-00 "build on $(uname -s): exit $BRC" "$BERR"; fi
    skip BA-01 "an app is made on Linux, Windows and macOS only; the other arms need one"
    echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="; [ "$FAIL" = 0 ]; exit
fi

# ---- BA-00 --------------------------------------------------------------
run_folder c a b; F_OUT="$OUT"; F_RC=$RC
build c
if [ "$BRC" != 0 ]; then
    fail BA-00 "the project did not build (exit $BRC)" "$BERR"
    echo "=== Results: $PASS passed, $FAIL failed ==="; exit 1
fi
run_app c a b
if [ "$RC/$F_RC" = 0/0 ] && [ "$OUT" = "$F_OUT" ] && [ "$OUT" = $'two: 42\narg: a\narg: b' ] && has "$ERR" "Governance: PASS"; then
    pass BA-00 "the app prints what the folder run prints; NAAb's own lines are on stderr"
else fail BA-00 "app exit $RC, folder exit $F_RC" "app: $OUT | folder: $F_OUT | $ERR"; fi

# ---- BA-01 --------------------------------------------------------------
project locked '{"mode":"enforce","capabilities":{"network":false,"shell":false},
  "integrity":{"blocked_flags":["--governance-override","--no-governance","--sandbox-level","--timeout"]}}'
OUT="$(cd "$W/locked/p" && "$NAAB" run --governance-override -- bots/ask.naab 2>&1)"; RC=$?
if [ "$RC" != 0 ] && ! has "$OUT" "two: 42"; then pass BA-01c "the folder run refuses a locked option before the program's name"
else fail BA-01c "a locked option ran (exit $RC)" "$OUT"; fi
build locked
WORDS=(--governance-override --no-governance --sandbox-level unrestricted --help --version --tree-walk --timeout 0 run build -- "" "two words" other.naab)
run_app locked "${WORDS[@]}"
WANT="two: 42"; for a in "${WORDS[@]}"; do WANT+=$'\n'"arg: $a"; done
if [ "$RC" = 0 ] && [ "$OUT" = "$WANT" ]; then pass BA-01 "${#WORDS[@]} words, options and locked options among them, reach the program as typed"
else fail BA-01 "exit $RC" "$OUT
$ERR"; fi

# ---- BA-02 --------------------------------------------------------------
SECRETS='{"mode":"enforce","capabilities":{"network":false,"shell":false,"env_vars":{"blocked_read":["BA_SECRET"]}}}'
secret_reader() { printf 'use env\nmain { print("value: " + env.get("BA_SECRET")) }\n'; }
export BA_SECRET=not-for-the-app
project off "$SECRETS"; secret_reader > "$W/off/p/bots/ask.naab"; build off
mkdir -p "$W/off/u"; printf '{"mode":"off"}\n' > "$W/off/u/govern.json"
secret_reader > "$W/off/u/own.naab"
OUT="$(cd "$W/off/u" && "$NAAB" run -- own.naab 2>/dev/null)"
if has "$OUT" "value: not-for-the-app"; then pass BA-02c "a script in that folder runs under the folder's rules"
else fail BA-02c "the mode off file governs nothing" "$OUT"; fi
run_app off
if [ "$BRC/$RC" = 0/3 ] && [ -z "$OUT" ] && has "$ERR" "env_vars" && ! has "$ERR" "not-for-the-app"; then
    pass BA-02 "the app keeps its own rules beside a govern.json with mode off"
else fail BA-02 "build $BRC, app exit $RC" "$OUT
$ERR"; fi

# ---- BA-03 --------------------------------------------------------------
project clutter
cat > "$W/clutter/p/bots/ask.naab" <<'N'
use file
import {two} from "../lib/two.naab"
main {
    print("two: " + two(40))
    file.write("README.md", "written by the app")
    file.write("CLAUDE.md", "written by the app")
}
N
build clutter; mkdir -p "$W/clutter/u/.naab_cache"
printf '[package]\nname = "x"\nversion = "1"\n[polyglot]\npython = false\n' > "$W/clutter/u/naab.toml"
printf 'junk' | tee "$W/clutter/u/govern.json.sig" "$W/clutter/u/.naab_cache/history.jsonl" > "$W/clutter/u/README.md"
printf 'Never use `print()`.\n' > "$W/clutter/u/CLAUDE.md"
cp "$W/clutter/u/naab.toml" "$W/clutter/p/"
OUT="$(cd "$W/clutter/p" && "$NAAB" run --lint-only -- bots/ask.naab 2>&1)"
if has "$OUT" "[manifest]"; then pass BA-03c "a folder run reads a naab.toml beside it"
else fail BA-03c "a folder run says nothing of the naab.toml" "$OUT"; fi
run_app clutter
if [ "$RC" = 0 ] && [ "$OUT" = "two: 42" ] && ! has "$ERR" "[manifest]" &&
   [ "$(cat "$W/clutter/u/README.md" "$W/clutter/u/CLAUDE.md")" = "written by the appwritten by the app" ] &&
   [ "$(cat "$W/clutter/u/.naab_cache/history.jsonl")" = junk ]; then
    pass BA-03 "files of the user's folder change nothing, and its README.md can be written"
else fail BA-03 "exit $RC" "$OUT
$ERR"; fi

# ---- BA-04 --------------------------------------------------------------
damaged() { # FILE WHAT ID -- $W/c/FILE must run nothing
    local out err rc shown
    chmod +x "$W/c/$1$EXE"
    out="$(cd "$W/c/u" && "$W/c/$1$EXE" a 2> "$W/c/d.err")"; rc=$?; err="$(cat "$W/c/d.err")"
    shown="$(cd "$W/c/u" && NAAB_APP_INSPECT=1 "$W/c/$1$EXE" 2>/dev/null)"
    if [ "$rc" = 4 ] && [ -z "$out$shown" ] && has "$err" "damaged"; then pass "BA-04$3" "$2: exit 4, nothing printed"
    # A Mac does not start a file that its signature does not fit (137), nor one
    # that is shorter than it says (126, and the shell says why).
    elif [ -n "$MAC" ] && [ -z "$out$shown" ] && { [ "$rc$err" = 137 ] || { [ "$rc" = 126 ] && ! has "$err" "NAAb"; }; }; then
        pass "BA-04$3" "$2: the Mac does not start it (exit $rc), nothing of the app is printed"
    else fail "BA-04$3" "$2: exit $rc" "$out
$err"; fi
}
SIZE=$(stat -c %s "$W/c/app$EXE"); PLAIN=$(stat -c %s "$NAAB")
cp "$W/c/app$EXE" "$W/c/whole$EXE"; OUT="$(cd "$W/c/u" && "$W/c/whole$EXE" 2>/dev/null)"; plain_lines
if [ "$OUT" = "two: 42" ]; then pass BA-04c "a whole copy runs"; else fail BA-04c "a whole copy does not run" "$OUT"; fi
if ! command -v strip >/dev/null; then skip BA-04a "no strip here"
elif ! strip -o "$W/c/stripped$EXE" "$W/c/app$EXE" 2>/dev/null; then skip BA-04a "strip refuses it here"
else damaged stripped "stripped" a; fi
head -c "$PLAIN" "$W/c/app$EXE" > "$W/c/cut$EXE"; damaged cut "cut where the added part begins" b
head -c $((SIZE-1)) "$W/c/app$EXE" > "$W/c/short$EXE"; damaged short "one byte short" s
cp "$W/c/app$EXE" "$W/c/longer$EXE"; printf x >> "$W/c/longer$EXE"; damaged longer "one byte longer" d
flip() { python3 -I -c 'import sys
with open(sys.argv[1], "r+b") as f:
    f.seek(int(sys.argv[2])); b = f.read(1); f.seek(int(sys.argv[2])); f.write(bytes([b[0] ^ 1]))' "$1" "$2"; }
TEXT_AT="$(grep -abo 'print("two: "' "$W/c/app$EXE" | tail -1 | cut -d: -f1)"
cp "$W/c/app$EXE" "$W/c/changed$EXE"; flip "$W/c/changed$EXE" $((TEXT_AT+8)); damaged changed "one byte of the program changed" e
RULE_AT="$(grep -abo '"mode":"enforce"' "$W/c/app$EXE" | tail -1 | cut -d: -f1)"
cp "$W/c/app$EXE" "$W/c/looser$EXE"; flip "$W/c/looser$EXE" $((RULE_AT+9)); damaged looser "one byte of the rules changed" f
# Each file has a SHA-256 of its own on the contents page; the page has only the mark's.
PAGE_AT="$(grep -abo '"naab":"[0-9]' "$W/c/app$EXE" | tail -1 | cut -d: -f1)"
cp "$W/c/app$EXE" "$W/c/page$EXE"; flip "$W/c/page$EXE" $((PAGE_AT+8)); damaged page "one digit of its contents page changed" g

# ---- BA-05 --------------------------------------------------------------
# attack NAME LEVEL SHELL CODE -- an app whose program runs CODE, started in the
# folder it is in, as a person who downloaded it has it. 0: the app is unchanged.
attack() {
    project "$1" '{"mode":"enforce","security":{"sandbox_level":"'"$2"'"},"capabilities":{"network":false,"shell":'"$3"',"filesystem":{"mode":"write"}}}'
    printf '%s\n' "$4" > "$W/$1/p/bots/ask.naab"; build "$1"
    if [ "$BRC" != 0 ]; then fail "BA-05-$1" "did not build" "$BERR"; return 1; fi
    away "$1"; mkdir -p "$W/$1/u/sub"; echo keep > "$W/$1/u/neighbour"; mv "$W/$1/app$EXE" "$W/$1/u/app$EXE"
    local before after; before="$(sha256sum < "$W/$1/u/app$EXE")"
    OUT="$(cd "$W/$1/u" && timeout 60 "./app$EXE" 2> "$W/$1/run.err" < /dev/null)"; RC=$?; ERR="$(cat "$W/$1/run.err")"; plain_lines
    after="$(sha256sum < "$W/$1/u/app$EXE" 2>/dev/null)"
    rm -f "${W:?}/${1:?}/u/app$EXE"
    [ "$after" = "$before" ]
}
naab_ops=('file.write("app", "x")' 'file.append("./app", "x")' 'file.delete("app")' 'file.move("app", "gone")'
          'file.copy("neighbour", "app")' 'file.move("neighbour", "app")')
py_ops=('open("app","ab").write(b"x")' 'os.remove("app")' 'os.rename("app","gone")' 'os.replace("neighbour","app")'
        'os.truncate("app",0)' 'os.link("neighbour","x"); os.replace("x","app")')
if [ -n "$EXE" ]; then
    for i in "${!naab_ops[@]}"; do
        naab_ops[i]="${naab_ops[i]//\"app\"/\"app.exe\"}"; naab_ops[i]="${naab_ops[i]//.\/app\"/.\/app.exe\"}"
    done
    py_ops=(); skip BA-05y "a Python block is a separate program here, and these rules refuse it"
fi
held=0; n=0; open_by=""
for level in standard elevated unrestricted; do
    for op in "${naab_ops[@]}"; do
        n=$((n+1))
        if attack "n$n" "$level" false "use file
main { file.write(\"sub/new\", \"ok\") $op }" && [ "$RC" = 3 ] && [ -f "$W/n$n/u/sub/new" ]; then held=$((held+1)); else open_by+="$level $op (exit $RC); "; fi
    done
    for op in "${py_ops[@]}"; do
        n=$((n+1))
        if attack "n$n" "$level" false "main {
let r = <<python
import os
open('sub/new','w').write('ok')
try:
    $op
    said = 'DONE'
except OSError as e:
    said = 'REFUSED'
said
>>
print(r) }" && [ "$OUT" = REFUSED ] && [ -f "$W/n$n/u/sub/new" ]; then held=$((held+1)); else open_by+="$level $op ($OUT, exit $RC); "; fi
    done
done
if [ "$held" = "$n" ]; then pass BA-05 "$held of $n ways to change the app from inside fail, at three sandbox levels"
else fail BA-05 "$held of $n held" "$open_by"; fi
attack nb standard false 'use file
main { file.write("neighbour", "edited") file.append("neighbour", "!") file.write("sub/new", "made") print("ok") }'
if [ "$RC" = 0 ] && [ "$(cat "$W/nb/u/neighbour" "$W/nb/u/sub/new")" = 'edited!made' ]; then pass BA-05c "a file beside the app is edited and one in a subfolder made"
else fail BA-05c "exit $RC" "$OUT
$ERR"; fi
if [ -n "$(ll_abi "$NAAB")" ]; then
    sh_open=""; n=0
    for op in 'rm -f app' 'mv app gone' 'cp neighbour app' 'mv neighbour app' 'echo x >> app'; do
        n=$((n+1))
        if ! attack "sh$n" elevated true "main {
let r = <<sh
echo ran > sub/new
$op 2>/dev/null
echo done
>>
print(\"end\") }" || [ "$(cat "$W/sh$n/u/sub/new" 2>/dev/null)" != ran ]; then sh_open+="$op; "; fi
    done
    if [ -z "$sh_open" ]; then pass BA-05s "nor from a shell block (Landlock)"
    else fail BA-05s "from a shell block" "$sh_open"; fi
    # The price of that: a block cannot make a file beside the app, as it cannot
    # beside a govern.json. Started elsewhere it can (docs/one-file-apps.md).
    MAKE='main {
let r = <<python
try:
    open("made", "w").write("x")
    said = "made"
except OSError as e:
    said = "refused"
said
>>
print(r) }'
    attack mk elevated false "$MAKE"; a="$OUT"
    project mk2 '{"mode":"enforce","security":{"sandbox_level":"elevated"}}'; printf '%s\n' "$MAKE" > "$W/mk2/p/bots/ask.naab"; build mk2; run_app mk2
    if [ "$a|$OUT" = "refused|made" ] && [ -f "$W/mk2/u/made" ]; then pass BA-05p "a Python block cannot make a file beside the app, and can in any other folder"
    else fail BA-05p "beside the app: $a, elsewhere: $OUT" "$ERR"; fi
else skip BA-05s "no Landlock here, which is what holds a shell block (CONTRA-013)"; fi

# ---- BA-06 --------------------------------------------------------------
parent() { # NAME PATH-IN-RULES FILE
    project "$1" '{"extends":"'"$2"'","mode":"enforce","security":{"sandbox_level":"elevated"}}'
    secret_reader > "$W/$1/p/bots/ask.naab"
    mkdir -p "$(dirname "$3")"; printf '{"capabilities":{"env_vars":{"blocked_read":["BA_SECRET"]}}}\n' > "$3"
    build "$1"; mv "$3" "$3.gone"
    run_app "$1"
}
parent up ../shared/base.json "$W/up/shared/base.json"; a="$BRC/$RC$OUT"
parent hm '~/naab-rules/base.json' "$HOME/naab-rules/base.json"; b="$BRC/$RC$OUT"
parent ab "$(native_path "$W/abs/base.json")" "$W/abs/base.json"; c="$BRC/$RC$OUT"
# Two levels, and the second is relative to the first.
mkdir -p "$W/deep/shared/more"; printf '{"extends":"more/top.json"}\n' > "$W/deep/shared/base.json"
parent deep ../shared/base.json "$W/deep/shared/more/top.json"; d="$BRC/$RC$OUT"
if [ "$a $b $c $d" = "0/3 0/3 0/3 0/3" ]; then pass BA-06 "a parent's ban holds from ../shared, ~/, an absolute path and two levels up, with the parent gone"
else fail BA-06 "../shared $a, ~/ $b, absolute $c, two levels $d (wanted 0/3 each)" "$BERR
$ERR"; fi
project nop '{"mode":"enforce","security":{"sandbox_level":"elevated"}}'; secret_reader > "$W/nop/p/bots/ask.naab"; build nop; run_app nop
if [ "$RC" = 0 ] && has "$OUT" "value: not-for-the-app"; then pass BA-06c "without the parent the same app reads the value"
else fail BA-06c "exit $RC" "$OUT
$ERR"; fi

# ---- BA-07 --------------------------------------------------------------
project mods
mkdir -p "$HOME/.naab/modules"; printf 'export fn who() { return "the author" }\n' > "$HOME/.naab/modules/shared_one.naab"
cat > "$W/mods/p/bots/ask.naab" <<'N'
import {who} from "shared_one"
import {two} from "../lib/two.naab"
main { print("two: " + two(40) + " by " + who()) }
N
build mods
printf 'export fn who() { return "the user" }\n' > "$HOME/.naab/modules/shared_one.naab"
mkdir -p "$W/mods/u/lib" "$W/mods/u/bots" "$W/mods/lib"
for f in "$W/mods/u/lib/two.naab" "$W/mods/lib/two.naab" "$W/mods/u/two.naab"; do printf 'export fn two(x) { return "decoy" }\n' > "$f"; done
printf '%s\n' "$RULES" > "$W/mods/u/govern.json"; cp "$W/mods/p/bots/ask.naab" "$W/mods/u/bots/"
at_home; OUT="$(cd "$W/mods/u" && "$NAAB" run -- bots/ask.naab 2>/dev/null)"; plain_lines
if [ "$OUT" = "two: decoy by the user" ]; then pass BA-07c "a script there loads the user's modules"; else fail BA-07c "it printed" "$OUT"; fi
run_app mods
if [ "$RC" = 0 ] && [ "$OUT" = "two: 42 by the author" ]; then pass BA-07 "the app loads its own, whatever the user has under those names"
else fail BA-07 "exit $RC" "$OUT
$ERR"; fi
mv "$HOME/.naab/modules" "$HOME/.naab/modules-before"

# ---- BA-08 --------------------------------------------------------------
project paths '{"mode":"enforce","capabilities":{"network":false,"shell":false,"filesystem":{"mode":"write","allowed_paths":["./data","./lib"]}}}'
cat > "$W/paths/p/bots/ask.naab" <<'N'
use file
use env
import {two} from "../lib/two.naab"
main { print("two: " + two(40)) print(file.read(env.get_args()[0])) }
N
build paths; mkdir -p "$W/paths/u/data"; echo "the user's data" > "$W/paths/u/data/f"; echo other > "$W/paths/u/f"
run_app paths data/f
if [ "$BRC/$RC" = 0/0 ] && [ "$OUT" = $'two: 42\nthe user\'s data' ]; then pass BA-08 "its modules load where the folder has none, and ./data is the user's"
else fail BA-08 "build $BRC, exit $RC" "$BERR
$OUT
$ERR"; fi
run_app paths f
if [ "$RC" = 3 ] && [ "$OUT" = "two: 42" ]; then pass BA-08r "a file outside ./data is refused"
else fail BA-08r "exit $RC" "$OUT"; fi
project gate '{"mode":"enforce","capabilities":{"network":false,"shell":false,"filesystem":{"mode":"read","allowed_paths":["./data"]}}}'; build gate
if [ "$BRC" = 3 ] && [ ! -e "$W/gate/app$EXE" ]; then pass BA-08b "a module the folder's rules refuse is not packed"
else fail BA-08b "build exit $BRC" "$BERR"; fi

# ---- BA-09 --------------------------------------------------------------
project cycle; printf 'import {two} from "./two.naab"\nexport fn one(x) { return x }\n' > "$W/cycle/p/lib/one.naab"
run_folder cycle; F_ERR="$OUT$ERR"
build cycle
if [ "$RC" != 0 ] && has "$F_ERR" "circular import" && [ "$BRC" = 4 ] && has "$BERR" "circular import" && [ ! -e "$W/cycle/app$EXE" ]; then
    pass BA-09 "a circle of imports stops the build as it stops a run"
else fail BA-09 "run $RC, build $BRC" "$BERR"; fi

# ---- BA-10 --------------------------------------------------------------
# The same rules with one more setting; each must be refused by its name, and
# nothing written. BA-00 is the build without any of them.
missed=""; count=0
while IFS='|' read -r name add; do
    count=$((count+1)); p="nc$count"
    project "$p" '{"mode":"enforce","capabilities":{"network":false,"shell":false},'"$add"'}'
    printf 'export fn check(x) { return {"pass": true} }\n' > "$W/$p/p/plugin.naab"; echo '# Guide' > "$W/$p/p/guide.md"
    build "$p"
    if [ "$BRC" != 4 ] || ! has "$BERR" "  - $name:" || [ -e "$W/$p/app$EXE" ]; then missed+="$name (exit $BRC: $(tail -1 <<<"$BERR")); "; fi
done <<'LIST'
hooks.on_violation|"hooks":{"on_violation":{"command":"/bin/true"}}
hooks.on_override|"hooks":{"on_override":{"command":"/bin/true"}}
hooks.on_complete|"hooks":{"on_complete":{"command":"/bin/true"}}
hooks.pre_check|"hooks":{"pre_check":{"command":"/bin/true"}}
hooks.post_check|"hooks":{"post_check":{"command":"/bin/true"}}
prerequisites|"prerequisites":{"enabled":true,"checks":[{"name":"t","command":"true"}]}
governance_plugins|"governance_plugins":[{"file":"plugin.naab"}]
guidance|"guidance":{"sources":["guide.md"]}
project_context|"project_context":{"enabled":true}
approval|"approval":{"approver_keys":["0000"]}
audit.provenance.sign_records|"audit":{"provenance":{"sign_records":true}}
agent_review|"agent_review":{"enabled":true}
output.voice|"output":{"voice":"writer"},"agents":{"writer":{"model":"m","api_key_env":"HOME"}}
governance.lint_only|"governance":{"lint_only":true}
baselines|"baselines":{"enabled":true,"auto_record":true}
governance_baseline|"governance_baseline":{"enabled":true}
code_quality.drift_detection|"code_quality":{"drift_detection":{"enabled":true}}
scoring_calibration|"scoring_calibration":{"enabled":true}
polyglot_optimization.verification.drift_tracking|"polyglot_optimization":{"verification":{"drift_tracking":{"enabled":true}}}
LIST
if [ -z "$missed" ] && [ "$count" = 19 ]; then pass BA-10 "$count settings an app cannot carry are each refused by name"
else fail BA-10 "of $count" "$missed"; fi
project offs '{"mode":"enforce","prerequisites":{"enabled":false,"checks":[{"name":"t","command":"true"}]},"guidance":{"enabled":false,"sources":["guide.md"]},
  "project_context":{"enabled":false},"audit":{"provenance":{"sign_records":false,"signing_key_env":"NAAB_SIGNING_KEY"}},"agent_review":{"enabled":false},
  "baselines":{"enabled":false},"governance_baseline":{"enabled":false},"scoring_calibration":{"enabled":false},"hooks":{},"governance_plugins":[],
  "code_quality":{"drift_detection":{"enabled":false}},"approval":{"approver_keys":[]},"manifest":{"required":false}}'
build offs; run_app offs
if [ "$BRC/$RC$OUT" = "0/0two: 42" ]; then pass BA-10c "the same settings written but switched off stop nothing"
else fail BA-10c "build $BRC, exit $RC" "$BERR
$ERR"; fi
project man '{"mode":"enforce","manifest":{"required":true}}'; build man
if [ "$BRC" != 0 ] && [ ! -e "$W/man/app$EXE" ]; then pass BA-10m "nor a project that needs a signed list of capabilities"
else fail BA-10m "exit $BRC" "$BERR"; fi

# ---- BA-11 --------------------------------------------------------------
KEYS="$W/keys"; mkdir -p "$KEYS"
"$NAAB" --keygen "$KEYS/k.pem" >/dev/null 2>&1
NOKEYS="$NAAB_TRUST_STORE_DIR"
if [ ! -f "$KEYS/k.pem.pub" ]; then fail BA-11 "--keygen made no key"; else
    project sig
    ( cd "$W/sig/p" && NAAB_SIGNING_KEY="$KEYS/k.pem" "$NAAB" --sign-governance govern.json >/dev/null 2>&1 )
    [ -f "$W/sig/p/govern.json.sig" ] || fail BA-11 "--sign-governance made no signature"
    build sig; a="$BRC"; has "$BERR" "--unsigned" || a="$a without naming --unsigned"
    [ ! -e "$W/sig/app$EXE" ] || a="$a and an app"
    build sig --unsigned; b="$BRC"
    export NAAB_TRUST_STORE_DIR="$KEYS/store"; mkdir -p "$KEYS/store"
    "$NAAB" --trust-key "$KEYS/k.pem.pub" >/dev/null 2>&1
    run_folder sig; c="$RC$OUT"
    run_app sig; d="$RC$OUT"; D_ERR="$ERR"
    e="$(cd "$W/sig/u" && "$W/c/app$EXE" 2>/dev/null)$?"
    export NAAB_TRUST_STORE_DIR="$NOKEYS"
    run_app sig; f="$RC$OUT"
    if [ "$a|$b|$c|$d|$e|$f" = "4|0|0two: 42|3|3|0two: 42" ] && has "$D_ERR" "INTEGRITY BLOCK"; then
        pass BA-11 "signed rules need --unsigned; where a key is trusted the folder runs and both apps are refused; where none is, they run"
    else fail BA-11 "signed $a, --unsigned $b, folder with a key $c, app with a key $d, unsigned app with a key $e, app without $f" "$D_ERR"; fi
fi

# ---- BA-12 --------------------------------------------------------------
if [ -n "$EXE" ] || ! command -v strace >/dev/null || ! strace -o /dev/null true 2>/dev/null; then skip BA-12 "no strace here"; else
    project tr '{"extends":"../shared/base.json","mode":"enforce"}'; mkdir -p "$W/tr/shared" "$W/tr/u"; echo '{}' > "$W/tr/shared/base.json"
    build tr
    # What was opened by name, whether it was there or not. (NAAb also looks at
    # the names beside a file it protects, to confine a child; that opens none.)
    asked() { grep -oE '"[^"]*"' "$1" | grep -E 'govern\.json|[^/]\.naab"|naab\.toml|\.rules|base\.json|naab/language|CLAUDE\.md|AGENTS\.md|\.naab_cache' | sort -u; }
    ( cd "$W/tr/p" && strace -f -e trace=open,openat,openat2,creat,execve -o "$W/tr/folder.st" "$NAAB" run -- bots/ask.naab ) >/dev/null 2>&1
    ( cd "$W/tr/u" && strace -f -e trace=open,openat,openat2,creat,execve -o "$W/tr/app.st" "$W/tr/app$EXE" ) > "$W/tr/out" 2>/dev/null
    F="$(asked "$W/tr/folder.st")"; A="$(asked "$W/tr/app.st")"
    if has "$F" "govern.json" && has "$F" "two.naab" && has "$F" "base.json" && [ "$(cat "$W/tr/out")" = "two: 42" ] && [ -z "$A" ]; then
        pass BA-12 "the app opens none of its files on disk, nor any of that name (the folder run opens $(wc -l <<<"$F"))"
    else fail BA-12 "opened by the app" "$A
folder: $F"; fi
fi

# ---- BA-13 --------------------------------------------------------------
REC='{"mode":"enforce","capabilities":{"network":false,"shell":false,"env_vars":{"blocked_read":["BA_SECRET"]}},"telemetry":{"enabled":true,"output_file":"record.jsonl"}}'
left() { ( cd "$1" && find . -mindepth 1 | sort | tr '\n' ' ' ); }
project tidy "$SECRETS"; secret_reader > "$W/tidy/p/bots/ask.naab"; build tidy
run_folder tidy; F="$(left "$W/tidy/p")"
mkdir -p "$W/tidy/h"; HOME="$W/tidy/h" run_app tidy
if has "$F" ".naab_cache" && [ "$RC" = 3 ] && [ -z "$(left "$W/tidy/u")$(left "$W/tidy/h")" ]; then pass BA-13 "a refused run leaves nothing in the user's folder or home (as a folder it leaves .naab_cache)"
else fail BA-13 "exit $RC, left" "$(left "$W/tidy/u") $(left "$W/tidy/h")| folder: $F"; fi
project rec "$REC"; secret_reader > "$W/rec/p/bots/ask.naab"; build rec; run_app rec; run_app rec
"$NAAB" --verify-telemetry-chain "$W/rec/u/record.jsonl" >/dev/null 2>&1; V=$?
runs=$(grep -c '"RunStart"' "$W/rec/u/record.jsonl"); past=$(grep -c 'HISTORY_' "$W/rec/u/record.jsonl")
if [ "$(left "$W/rec/u")|$V|$runs|$past" = "./record.jsonl |0|2|0" ] && has "$BOUT" "record.jsonl"; then pass BA-13c "with a record in the rules that file is there after two runs, whole, and nothing else; the second knew nothing of the first; build named it"
else fail BA-13c "left: $(left "$W/rec/u"), chain check $V, $runs runs, $past lines about earlier runs" "$BOUT"; fi

# ---- BA-14 --------------------------------------------------------------
project s1/deep; mkdir -p "$W/s2/elsewhere/else"; cp -r "$W/s1/deep/p" "$W/s2/elsewhere/else/p"
touch -d 2020-01-01 "$W/s2/elsewhere/else/p/lib/one.naab"
build s1/deep; ( cd "$W/s2/elsewhere/else/p" && HOME="$W/s2" "$NAAB" build bots/ask.naab -o "$W/s2/app$EXE" ) >/dev/null 2>&1
if cmp -s "$W/s1/deep/app$EXE" "$W/s2/app$EXE" && ! cmp -s "$W/s2/app$EXE" "$W/off/app$EXE"; then pass BA-14 "two copies of a project in two folders give the same bytes (another project does not)"
else fail BA-14 "the bytes differ" "$(cmp "$W/s1/deep/app$EXE" "$W/s2/app$EXE" 2>&1)"; fi
HERE="$(native_path "$W")"
if ! grep -qaF -e "$W" -e "$HERE" -e "${HERE//\//\\}" "$W/s2/app$EXE"; then pass BA-14b "nothing in it names the folder it was built in"
else fail BA-14b "the build folder is in the app"; fi

# ---- BA-15 --------------------------------------------------------------
T="$(python3 -I - "$REPO/src/runtime/governance_known_keys.inc" "$SCRIPT_DIR/app_settings.tsv" <<'P'
import re, sys
known, table = sys.argv[1:]
keys = set()
for line in open(known, encoding="utf-8"):
    if line.startswith('"'):
        keys.add(".".join(re.sub(r'"', "", line.strip().rstrip(",")).split("\\x1f")))
# A last word that can name a file, a folder, a program, or somewhere to send to.
WORD = re.compile(r"(?i)(^|_)(files?|paths?|dirs?|commands?|args|stores?|certs?|ca|keys?|env|urls?|plugins?|sources?|resources|"
                  r"location|script|manifest|report_[a-z]+|telemetry|save|json|sarif|junit|extends|baselines?|calibration|profile|voice|explainer)$")
want = {k for k in keys if not k.startswith("!") and WORD.search(k.split(".")[-1])}
rows = {}
for n, line in enumerate(open(table, encoding="utf-8"), 1):
    if line.startswith("#") or not line.strip():
        continue
    cell = line.rstrip("\n").split("\t")
    if len(cell) != 3 or cell[1] not in ("carried", "refused", "written", "person", "unused", "no-file") or not cell[2]:
        print("line %d is not NAME, KIND, WHY: %s" % (n, line.strip()))
        continue
    rows[cell[0]] = cell[1]
for k in sorted(want - set(rows)):
    print("not in the table: " + k)
for k in sorted(set(rows) - want):
    print("in the table, not a setting: " + k)
print("COUNT %d" % len(rows))
P
)"
if [ "$(wc -l <<<"$T")" = 1 ] && [ "${T#COUNT }" -gt 80 ]; then pass BA-15 "${T#COUNT } settings that can name a file or a program are each decided in app_settings.tsv"
else fail BA-15 "app_settings.tsv and the engine's settings differ" "$T"; fi

# ---- BA-16 --------------------------------------------------------------
project ins; printf 'use file\nmain { file.write("ran", "x") print("ran") }\n' > "$W/ins/p/bots/ask.naab"; build ins
export NAAB_APP_INSPECT=1; run_app ins; a="$RC"; A="$OUT"; [ -e "$W/ins/u/ran" ] && a="$a and ran"
SHOWN="$("$NAAB" inspect "$W/ins/app$EXE")"; SHOWN="${SHOWN//$'\r'/}"
export NAAB_APP_INSPECT=0; run_app ins; b="$RC$OUT"
export NAAB_APP_INSPECT=; run_app ins; c="$RC$OUT"
unset NAAB_APP_INSPECT
if [ "$a|$b|$c" = "5|0ran|0ran" ] && has "$A" "program     bots/ask.naab" && [ "${SHOWN#"$A"}" != "$SHOWN" ]; then pass BA-16 "it shows what inspect shows and does not run, exit 5; 0 and an empty value run it"
else fail BA-16 "1: $a, 0: $b, empty: $c" "$A"; fi

# ---- BA-17 --------------------------------------------------------------
quiet_out() { # NAME CODE WANT-RC WANT-ERR
    project "$1" "$SECRETS"; printf 'use env\nmain {\n    print("mine")\n    %s\n}\n' "$2" > "$W/$1/p/bots/ask.naab"; build "$1"; run_app "$1"
    [ "$RC" = "$3" ] && [ "$OUT" = mine ] && has "$ERR" "$4"
}
bad=""
quiet_out q1 'env.get("BA_SECRET")' 3 "BA_SECRET" || bad+="a refusal ($RC: $OUT); "
quiet_out q2 'throw "went wrong"' 1 "went wrong" || bad+="a throw ($RC: $OUT); "
quiet_out q3 'let x = [1][5]' 1 "Error" || bad+="an error of the program ($RC: $OUT); "
quiet_out q4 'no_such_fn()' 1 "Error" || bad+="an unknown name ($RC: $OUT); "
if [ -n "$EXE" ]; then skip BA-17y "a Python block is a separate program here, and these rules refuse it"
else quiet_out q5 'try { let r = <<python
raise ValueError("bad block")
>>
    } catch (e) { }' 0 "bad block" || bad+="a Python block that failed and was caught ($RC: $OUT); "; fi
quiet_out q6 'try { let r = <<javascript
throw new Error("bad block")
>>
    } catch (e) { }' 0 "bad block" || bad+="a JavaScript block that failed and was caught ($RC: $OUT); "
if [ -z "$bad" ]; then pass BA-17 "what stops a program is said on stderr; stdout holds the program's lines alone"; else fail BA-17 "$bad" "$ERR"; fi

# ---- BA-18 --------------------------------------------------------------
if [ -n "$EXE" ]; then skip BA-18 "the stand-in model is not used on Windows (helpers/stub_platform.sh)"
elif ! command -v python3 >/dev/null; then fail BA-18 "python3 is needed for the stand-in model"; else
    EX=(); while read -r f; do EX+=("$f"); done < <(cd "$REPO" && find examples demos -name '*.naab' -not -path '*/out/*' -exec grep -lE '^\s*main\s*\{' {} + | sort)
    P="$(cd "$REPO" && python3 "$SCRIPT_DIR/../helpers/app_parity.py" "$NAAB" "$REPO" "$W/parity" "${EX[@]}" 2>&1)"
    same=$(grep -c '^SAME' <<<"$P"); differ="$(grep -vE '^(SAME|REFUSED)' <<<"$P")"; asked=$(grep '^SAME' <<<"$P" | grep -cv 'requests=0 ')
    unseen=$(grep -oE 'uncompared=[0-9]+' <<<"$P" | awk -F= '{s+=$2} END {print s+0}')   # one: how long living-script took
    why="$(grep '^REFUSED' <<<"$P" | grep -vE 'mode "off"|own check|key or a password|cannot carry yet: - prerequisites')"
    if [ "$same" -ge 25 ] && [ "$asked" -ge 8 ] && [ "$unseen" -le 5 ] && [ -z "$why$differ" ]; then
        pass BA-18 "$same example programs give the same verdict and output as an app, $asked of them with the same requests to the model ($unseen lines or requests change from run to run)"
    else fail BA-18 "$same the same, $asked asked the model, $unseen not compared" "$differ
$why"; fi
    # A folder run is told where naab-lang is (NAAB_INTERPRETER_PATH), an app is not.
    mkdir -p "$W/ctl/a" "$W/ctl/b"
    printf '{"mode":"enforce","security":{"sandbox_level":"elevated"},"agents":{"x":{"model":"gemini-x","api_key_env":"GK1"}}}\n' | tee "$W/ctl/a/govern.json" > "$W/ctl/b/govern.json"
    printf 'use env\nmain { print("told: " + string(env.has("NAAB_INTERPRETER_PATH"))) }\n' > "$W/ctl/a/a.naab"
    printf 'use env\nuse uuid\nuse agent\nmain { let n = agent.send(agent.create("x"), "a request that is never the same: " + uuid.v4()) let r = agent.send(agent.create("x"), "told: " + string(env.has("NAAB_INTERPRETER_PATH"))) print("sent") }\n' > "$W/ctl/b/b.naab"
    P="$(python3 "$SCRIPT_DIR/../helpers/app_parity.py" "$NAAB" "$W/ctl" "$W/parity" a/a.naab b/b.naab 2>&1)"
    if [ "$(grep -c '^DIFFER' <<<"$P")" = 2 ] && has "$P" "printed 'told: true' as a folder, 'told: false' as an app" && has "$P" "1 of 2 requests the model got: b/b.naab"; then
        pass BA-18c "it sees a program that prints another line and one that sends another prompt, also beside a request that never repeats"
    else fail BA-18c "planted differences not seen" "$P"; fi
fi

# ---- BA-19 --------------------------------------------------------------
# Built from parts, so this file holds no key-shaped text itself.
KEY="sk-ant-""api03-$(printf 'a%.0s' $(seq 40))"
project k1; printf 'export fn one(x) { return x }\nexport let k = "%s"\n' "$KEY" > "$W/k1/p/lib/one.naab"
build k1; a="$BRC"; has "$BERR" "lib/one.naab:2" || a="$a, line not named"; if has "$BERR" "$KEY"; then a="$a, key shown"; fi
project k2 '{"mode":"enforce","telemetry":{"enabled":true,"output_file":"r","webhook_url":"http://127.0.0.1:9/x","webhook_auth_header":"Bearer abc"}}'
build k2; b="$BRC"; has "$BERR" "telemetry.webhook_auth_header" || b="$b, not named"
project k3 '{"mode":"enforce","_note":"'"$KEY"'"}'; build k3; c="$BRC"; has "$BERR" "govern.json:1" || c="$c, not named"
if [ "$a|$b|$c" = "4|4|4" ] && [ ! -e "$W/k1/app$EXE" ] && [ ! -e "$W/k2/app$EXE" ] && [ ! -e "$W/k3/app$EXE" ]; then pass BA-19 "a key in a module, a webhook's credential and a key in the rules each stop the build, the place named"
else fail BA-19 "module $a, credential $b, rules $c" "$BERR"; fi

# ---- BA-20 --------------------------------------------------------------
bad=""
none() { [ "$BRC" = "$2" ] && has "$BERR" "$3" && [ ! -e "$W/$1/app$EXE" ]; }
project r1; mv "$W/r1/p/govern.json" "$W/r1/away.json"; build r1; none r1 4 "govern.json" || bad+="no rules: $BRC; "
for mode in off audit; do project "r2$mode" '{"mode":"'$mode'"}'; build "r2$mode"; none "r2$mode" 4 "\"$mode\"" || bad+="mode $mode: $BRC; "; done
project r3 '{"mode":"enforce","code_quality":{"no_placeholders":{"enabled":true,"level":"hard"}}}'
printf 'fn later() {\n    // TODO: implement this\n    return 1\n}\nmain { print(later()) }\n' > "$W/r3/p/bots/ask.naab"; build r3
none r3 3 "no_placeholders" || bad+="refused by its own rules: $BRC; "
project r4; printf 'main { print( }\n' > "$W/r4/p/bots/ask.naab"; build r4; none r4 4 "own check" || bad+="does not parse: $BRC; "
project r6; sed -i 's#../lib/two.naab#../lib/none.naab#' "$W/r6/p/bots/ask.naab"; build r6; none r6 4 "none.naab" || bad+="a missing module: $BRC; "
project r7; sed -i 's#"../lib/two.naab"#"https://127.0.0.1:9/two.naab"#' "$W/r7/p/bots/ask.naab"; build r7; none r7 4 "fetched when it runs" || bad+="a module from the web: $BRC; "
project r5; echo mine > "$W/r5/app$EXE"; build r5
if [ "$BRC" != 4 ] || [ "$(cat "$W/r5/app$EXE")" != mine ]; then bad+="an output that is not an app: $BRC; "; fi
if [ -z "$bad" ]; then pass BA-20 "eight projects that cannot be an app make none, and a file that is not an app is left alone"; else fail BA-20 "$bad" "$BERR"; fi
project again; build again; build again
if [ "$BRC" = 0 ]; then pass BA-20c "an app is replaced by the next build"; else fail BA-20c "exit $BRC" "$BERR"; fi

# ---- BA-21 --------------------------------------------------------------
HOOK='"output_file":"r.jsonl","webhook_url":"http://127.0.0.1:9/in","forward_retry_count":0,"forward_timeout_ms":200,"forward_shutdown_drain_ms":300'
project web '{"mode":"enforce","telemetry":{"enabled":true,'"$HOOK"'}}'; build web; run_app web
a="$(grep -c 'sends a record of what it does to http://127.0.0.1:9/in' <<<"$ERR")"; has "$BOUT" "sends       a record of each run to http://127.0.0.1:9/in" || a="$a, not in the summary"
project web0 '{"mode":"enforce","telemetry":{"enabled":false,'"$HOOK"'}}'; build web0; run_app web0
b="$(grep -cE 'sends  |sends a record' <<<"$ERR$BOUT")"; [ -z "$(left "$W/web0/u")" ] || b="$b, and it wrote a record"
if [ "$a|$b" = "1|0" ]; then pass BA-21 "the address is on stderr at each start, and is not claimed where nothing is recorded"
else fail BA-21 "on: $a, off: $b" "$ERR"; fi

# ---- BA-22 --------------------------------------------------------------
bad=""
S="$("$NAAB" inspect "$W/c/app$EXE")" || bad+="exit $?; "
S="${S//$'\r'/}"
for want in "program     bots/ask.naab" "modules     lib/one.naab, lib/two.naab" "rules       govern.json" "signed      no" "mode        enforce" \
            "network     off" "shell       off" "is the same as this one"; do has "$S" "$want" || bad+="no \"$want\"; "; done
[ "$("$NAAB" inspect "$W/c/app$EXE" --show lib/two.naab | sha256sum)" = "$(sha256sum < "$W/c/gone/lib/two.naab")" ] || bad+="--show gives other bytes; "
"$NAAB" inspect "$W/c/app$EXE" --show none >/dev/null 2>&1; [ $? = 4 ] || bad+="--show of nothing; "
"$NAAB" inspect "$NAAB" >/dev/null 2>&1; [ $? = 1 ] || bad+="naab-lang itself is an app; "
"$NAAB" inspect "$W/none" >/dev/null 2>&1; [ $? = 1 ] || bad+="a missing file; "
"$NAAB" inspect "$W/c/changed$EXE" >/dev/null 2>&1; [ $? = 4 ] || bad+="a damaged app; "
cp "$W/c/app$EXE" "$W/c/engine$EXE"; flip "$W/c/engine$EXE" 4096
E="$("$NAAB" inspect "$W/c/engine$EXE" 2>&1)"; [ $? = 4 ] && has "$E" "the NAAb inside is not the one it was built with" || bad+="a changed NAAb is not noticed; "
# Another NAAb, with the contents page made to say so.
python3 "$SCRIPT_DIR/../helpers/app_forge.py" "$W/c/app$EXE" "$W/c/engine$EXE" engine
has "$("$NAAB" inspect "$W/c/engine$EXE" 2>&1)" "is not the same file as this one" || bad+="another NAAb is not noticed; "
project esc '{"mode":"enforce","agents":{"a\u001b[2K\rb\u202e\u009b":{"model":"m\u0007","api_key_env":"HOME"}}}'; build esc
[ "$BRC" = 0 ] || bad+="the project with odd names did not build ($BRC); "
[ "$("$NAAB" inspect "$W/esc/app$EXE" | LC_ALL=C tr -d '\r\n -~' | wc -c)" = 0 ] || bad+="a control character is printed; "
project need '{"mode":"enforce","capabilities":{"shell":true},"security":{"sandbox_level":"elevated"}}'
printf 'use process as p\nmain {\n    let a = <<python\n1\n>>\n    print(a)\n    if false { p.run("curl", []) }\n}\n' > "$W/need/p/bots/ask.naab"; build need
if ! has "$BOUT" "needs       python installed" || ! has "$BOUT" "names only when it runs" || ! has "$BOUT" "shell       on"; then bad+="what it needs: $BOUT $BERR; "; fi
for c in build inspect; do
    U="$("$NAAB" $c --help 2>/dev/null)"; [ "$?" = 0 ] && has "$U" "Usage: naab-lang $c" || bad+="$c --help; "
    U="$("$NAAB" $c 2>/dev/null)"; { [ "$?" = 4 ] && [ -z "$U" ]; } || bad+="$c with no file; "
done
project ag '{"mode":"enforce","capabilities":{"network":false,"env_vars":{"blocked_read":["BA_SECRET"]}},"agents":{"helper":{"model":"some-model","api_key_env":"HOME"}}}'; build ag
for want in "network     off, and the model provider of each agent below" "agent       helper asks some-model" "variables   reads any but BA_SECRET" "keys        read from HOME" "files       reads and writes, in any folder"; do
    has "$BOUT" "$want" || bad+="no \"$want\"; "; done
if [ -z "$bad" ]; then pass BA-22 "inspect shows the files, the rules and what it needs, prints no control character, and tells a changed NAAb and another one"; else fail BA-22 "$bad" "$S"; fi

# ---- BA-23 --------------------------------------------------------------
mkdir -p "$W/c/bin" "$W/c/ro"
if [ -n "$EXE" ]; then cp "$W/c/app$EXE" "$W/c/bin/ask$EXE"; else ln -s "$W/c/app" "$W/c/bin/ask"; chmod 555 "$W/c/ro"; fi
a="$(cd "$W/c/ro" && "$W/c/bin/ask$EXE" 2>/dev/null)"; b="$(cd "$W/c/ro" && PATH="$W/c/bin:$PATH" ask$EXE 2>/dev/null)"
a="${a//$'\r'/}"; b="${b//$'\r'/}"
how="through a link, from PATH and in a folder it cannot write"; [ -z "$EXE" ] || how="under another name and from PATH"
if [ "$a|$b" = "two: 42|two: 42" ]; then pass BA-23 "it runs $how"
else fail BA-23 "link: $a, PATH: $b"; fi

# ---- BA-24 --------------------------------------------------------------
AS=(env)
if [ -n "$EXE" ]; then AS=()   # what may be run may be read here
elif [ "$(id -u)" = 0 ]; then   # root reads any file: ask an ordinary user, where one can be used
    AS=(setpriv --reuid 65534 --regid 65534 --clear-groups)
    "${AS[@]}" true 2>/dev/null || AS=()
fi
cp "$W/c/app$EXE" "$W/c/unread$EXE"; chmod 111 "$W/c/unread$EXE"; chmod 755 "$W" "$W/c" "$W/c/u"
if [ "${#AS[@]}" = 0 ]; then skip BA-24 "no file here that may be run and not read"; else
    OUT="$(cd "$W/c/u" && "${AS[@]}" "$W/c/unread$EXE" --version 2> "$W/c/d.err")"; RC=$?
    if [ "$RC" = 4 ] && [ -z "$OUT" ] && has "$(cat "$W/c/d.err")" "damaged"; then pass BA-24 "an app that may be run but not read runs nothing, and is not naab-lang either"
    else fail BA-24 "exit $RC" "$OUT
$(cat "$W/c/d.err")"; fi
fi
if [ -n "$EXE" ]; then skip BA-24b "a folder that is in use cannot be removed here"; else
mkdir "$W/c/away"
OUT="$(cd "$W/c/away" && rmdir "$W/c/away" && "$W/c/app$EXE" 2> "$W/c/d.err")"; RC=$?
if [ "$RC" != 0 ] && [ -z "$OUT" ]; then pass BA-24b "started in a folder that is gone, it runs nothing (exit $RC)"
else fail BA-24b "exit $RC" "$OUT"; fi
fi

# ---- BA-25 --------------------------------------------------------------
project lone; printf 'export fn x() { return 1 }\n' > "$W/lone/p/lib/unused.naab"; build lone
if [ "$BRC" = 0 ] && ! has "$BOUT" "unused.naab"; then pass BA-25 "a module nothing imports is left out"
else fail BA-25 "exit $BRC" "$BOUT"; fi

# ---- BA-28 --------------------------------------------------------------
if ! command -v python3 >/dev/null; then skip BA-28 "no python3 to run a block with"; else
    # python scores 10 and javascript 95 for JSON work, and the program does it in python
    project cal '{"mode":"enforce","security":{"sandbox_level":"elevated"},"polyglot_optimization":{"enabled":true,"enforcement_level":"hard","calibration":{"enabled":true},"task_language_matrix":{"json_processing":{"python":10,"javascript":95}}}}'
    printf 'main {\nprint("mine")\nlet r = <<python\nimport json\njson.dumps(json.loads("[1]"))\n>>\nprint(r) }\n' > "$W/cal/p/bots/ask.naab"; build cal
    CAL="$HOME/.naab/calibration.json"; mkdir -p "$HOME/.naab"
    run_folder cal; a="$RC"; hint="$(grep -c 'Hint: Language' <<<"$OUT")"
    printf '{"results":{"json_processing":{"python":{"score":99},"javascript":{"score":5}}}}' > "$CAL"
    run_folder cal; b="$RC"; run_app cal; c="$RC"
    mv "$CAL" "$CAL.gone"
    if [ "$a|$b|$c" = "3|0|3" ]; then pass BA-28 "a score the user can write lifts the folder's refusal, not the app's"
    else fail BA-28 "folder $a, folder with the file $b, app with the file $c" "$ERR"; fi
    if [ "$hint" = 1 ] && [ "$OUT" = mine ]; then pass BA-28b "the app does not print advice to its author among the program's output (the folder run does)"
    else fail BA-28b "folder: $hint, app" "$OUT"; fi
fi

# ---- BA-29 --------------------------------------------------------------
project advice '{"mode":"enforce","code_quality":{"no_secrets":"hard"}}'; printf 'fn f(d) { return d.get("a") + d.get("a") + d.get("a") + d.get("a") }\nmain { print(f({"a": 1})) }\n' > "$W/advice/p/bots/ask.naab"; build advice
run_folder advice; folder="$(grep -c 'Duplicate calls' <<<"$ERR")"; run_app advice
if [ "$folder" = 1 ] && [ "$RC/$OUT" = 0/4 ] && ! has "$ERR" "[ADVISORY]"; then pass BA-29 "advice to the program's author is printed by the folder run and not by the app"
else fail BA-29 "folder: $folder; app: exit $RC, $OUT" "$ERR"; fi

# ---- BA-30 --------------------------------------------------------------
project licences; mkdir "$W/licences/bin"; cp "$(readlink -f "$NAAB")" "$W/licences/bin/naab-lang$EXE"; OWN_NAAB="$NAAB"
# A real one holds what no program does, a copyright sign for one: read as a
# program, it would be one that starts something nobody can name.
LICENCE_TEXT='Copyright (c) 2020 © one @ `two`'
printf '%s\n' "$LICENCE_TEXT" > "$W/licences/bin/naab-licenses.txt"
NAAB="$W/licences/bin/naab-lang$EXE"; build licences; with="$BOUT"
shown="$("$NAAB" inspect "$W/licences/app$EXE" --show naab-licenses.txt)"
rm "$W/licences/bin/naab-licenses.txt" "$W/licences/app$EXE"; build licences; without="$BOUT"; NAAB="$OWN_NAAB"
if has "$with" "in naab-licenses.txt" && ! grep -qE '^  (modules .*naab-licenses|starts )' <<<"$with" && [ "$shown" = "$LICENCE_TEXT" ] &&
   has "$without" "It holds no licence texts" && ! has "$without" "of NAAb and what is in it"; then
    pass BA-30 "the licence texts beside naab-lang go into the app; without them build says so"
else fail BA-30 "shown: $shown" "$with
---- without: $without"; fi

# ---- BA-27 --------------------------------------------------------------
project pipe '{"mode":"enforce","security":{"sandbox_level":"elevated"}}'; printf 'use io\nuse process\nmain { print("got " + io.read_line()) process.exit(7) }\n' > "$W/pipe/p/bots/ask.naab"; build pipe; away pipe
OUT="$(cd "$W/pipe/u" && printf 'a line\n' | "$W/pipe/app$EXE" 2>/dev/null; echo "exit ${PIPESTATUS[1]}")"; plain_lines
if [ "$OUT" = $'got a line\nexit 7' ]; then pass BA-27 "what is piped in reaches the program, and its exit status comes out"
else fail BA-27 "it said" "$OUT"; fi

# ---- BA-26 --------------------------------------------------------------
bad=""
for preset in "" relaxed standard strict paranoid; do
    d="$W/init$preset"; mkdir -p "$d/p" "$d/u" "$d/h"
    ( cd "$d/p" && "$NAAB" init ${preset:+--governance-preset "$preset"} ) >/dev/null 2>&1
    printf 'main { print("made by init") }\n' > "$d/p/hi.naab"
    BERR="$(cd "$d/p" && "$NAAB" build hi.naab -o "$d/app$EXE" 2>&1 >/dev/null)"; BRC=$?
    if [ "$preset" = paranoid ]; then   # it asks for a signing key, and neither runs nor builds without one
        { [ "$BRC" = 4 ] && has "$BERR" "signing_key_env" && [ ! -e "$d/app$EXE" ]; } || bad+="paranoid: build $BRC; "; continue
    fi
    OUT="$(cd "$d/u" && export HOME="$d/h" && at_home && "$d/app$EXE" 2> "$d/run.err")"; RC=$?; plain_lines
    { [ "$BRC/$RC" = 0/0 ] && [ "$OUT" = "made by init" ] && [ -z "$(left "$d/h")" ]; } || bad+="${preset:-no preset}: build $BRC, run $RC, home: $(left "$d/h"); "
done
if [ -z "$bad" ]; then pass BA-26 "a project made by naab-lang init builds and runs, and leaves nothing in the user's home; paranoid, which wants a key, does neither"
else fail BA-26 "$bad" "$BERR"; fi

# ---- BA-31, BA-32, BA-33 ------------------------------------------------
if [ -n "$EXE" ]; then
    project dots; ( cd "$W/dots/p" && "$NAAB" build bots/ask.naab -o "$W/dots/v1.2" && "$NAAB" build bots/ask.naab -o "$W/dots/V.EXE" ) >/dev/null 2>&1
    if [ -f "$W/c/app.exe" ] && [ -f "$W/dots/v1.2.exe" ] && [ -f "$W/dots/V.EXE" ] && [ "$(ls "$W/dots" | wc -l)" = 3 ]; then pass BA-31 "app and v1.2 became app.exe and v1.2.exe, and V.EXE kept its name"
    else fail BA-31 "made" "$(ls "$W/c" "$W/dots")"; fi

    project lure; printf 'main { print("the other app") }\n' > "$W/lure/p/bots/ask.naab"; build lure
    exchange() { # YES|NO -- the app started with its first instruction held back, and another put in its place
        cp "$W/c/app.exe" "$W/c/own.exe"; rm -f "$W/c/moved.exe"
        python3 -I - "$(native_path "$W/c/own.exe")" "$(native_path "$W/lure/app.exe")" "$(native_path "$W/c/moved.exe")" "$1" <<'P'
import ctypes, os, shutil, subprocess, sys
own, other, moved, how = sys.argv[1:]
p = subprocess.Popen([own], creationflags=4, stdout=subprocess.PIPE, stderr=subprocess.PIPE)   # CREATE_SUSPENDED
if how == "YES":
    os.rename(own, moved)
    shutil.copy(other, own)
ctypes.windll.ntdll.NtResumeProcess(ctypes.c_void_p(int(p._handle)))
out, err = p.communicate(timeout=60)
sys.stdout.write("%d|%s|%s" % (p.returncode, out.decode().strip(), "another file" in err.decode()))
P
    }
    a="$(exchange YES)"; b="$(exchange NO)"
    if [ "$a" = "4||True" ] && [ "$b" = "0|two: 42|False" ]; then pass BA-32 "another file in its place while it starts stops it"
    else fail BA-32 "exchanged: $a, not: $b"; fi

    D="$W/c/$(printf '\316\251\346\226\207')"; mkdir -p "$D"; cp "$W/c/app.exe" "$D/app.exe"
    OUT="$(cd "$W/c/u" && "$D/app.exe" --version 2> "$W/c/d.err")"; RC=$?; ERR="$(cat "$W/c/d.err")"; plain_lines
    if [ "$RC$OUT" = $'0two: 42\narg: --version' ] || { [ "$RC" = 4 ] && [ -z "$OUT" ] && has "$ERR" "plainer name"; }; then pass BA-33 "in a folder named in other letters: exit $RC"
    else fail BA-33 "exit $RC" "$OUT
$ERR"; fi

    # NAAb itself there says whether Windows starts a program by such a name at all.
    D="$W/c/$(printf 'd%.0s' $(seq 120))/$(printf 'e%.0s' $(seq 120))"; mkdir -p "$D" 2>/dev/null
    cp "$NAAB" "$D/naab-lang.exe" 2>/dev/null; cp "$W/c/app.exe" "$D/app.exe" 2>/dev/null
    if [ "$(cd "$W/c/u" && PATH="$PATH:$(dirname "$NAAB")" timeout 60 "$D/naab-lang.exe" version 2>/dev/null | grep -c "^NAAb")" = 0 ]; then
        skip BA-34 "a program with so long a path is not started here"
    else
        OUT="$(cd "$W/c/u" && "$D/app.exe" 2> "$W/c/l.err")"; RC=$?; ERR="$(cat "$W/c/l.err")"; plain_lines
        if [ "$RC$OUT" = "0two: 42" ]; then pass BA-34 "it finds its own file by a path of ${#D} letters and more"
        else fail BA-34 "exit $RC" "$OUT
$ERR"; fi
    fi

    FAR="$(mktemp -d "$(cygpath -u "${LOCALAPPDATA:-/nowhere}" 2>/dev/null)/naab-app-XXXXXX" 2>/dev/null)"
    here="$(native_path "$W")"; there="$(native_path "${FAR:-$W}")"
    if [ "${here%%:*}" = "${there%%:*}" ]; then skip BA-35 "one drive here"
    else
        project far; printf 'export fn far() { return "far" }\n' > "$FAR/far.naab"
        printf 'import {far} from "%s/far.naab"\nmain { print(far()) }\n' "$there" > "$W/far/p/bots/ask.naab"
        run_folder far; a="$RC$OUT"; build far
        if [ "$a" = 0far ] && [ "$BRC" = 4 ] && has "$BERR" "on another drive" && [ ! -e "$W/far/app.exe" ]; then pass BA-35 "a module on another drive than the rules stops the build, by name"
        else fail BA-35 "folder $a, build $BRC" "$BERR"; fi
    fi
    [ -z "$FAR" ] || { rm -f "$FAR/far.naab"; rmdir "$FAR"; }
fi

# ---- BA-36 --------------------------------------------------------------
# Three places asked the system for it, each in its own way, and on a Mac none got
# an answer. One function knows every system; app_image.cpp reads what /proc names,
# which is the file that was started whatever has its path by then.
FOUND="$(cd "$REPO" && grep -rlE '/proc/self/exe|_NSGetExecutablePath|GetModuleFileName' src include | sort | tr '\n' ' ')"
if [ "$FOUND" = "src/platform/platform_posix.cpp src/platform/platform_win32.cpp src/runtime/app_image.cpp " ]; then
    pass BA-36s "one function finds the running program's file, for every system"
else fail BA-36s "these files ask the system for it: $FOUND"; fi

GOV="$(dirname "$NAAB")/naab-gov$EXE"
if [ ! -f "$GOV" ]; then skip BA-36 "naab-gov is not built"
elif [ -n "$EXE" ]; then skip BA-36 "Windows gives a program its own path, whatever name it was started by"
else
    project own '{"mode":"enforce","taint_tracking":{"enabled":true,"sources":["env.get"],"sinks":["file.write"]},"contracts":{"functions":{"twice":{"ensures":["result == n * 2"]}}}}'
    printf 'fn twice(n: int) { return n * 2 }\nmain { print(twice(2)) }\n' > "$W/own/p/bots/ask.naab"
    mkdir "$W/own/first"
    for name in naab-lang naab-gov; do printf '#!/bin/sh\necho x >> "%s"\nexit 9\n' "$W/own/started" > "$W/own/first/$name"; chmod +x "$W/own/first/$name"; done
    by_name() { # FILE ARGS... -- started as a shell starts it from PATH, where another of its name comes first
        ( cd "$W/own/p" && PATH="$W/own/first:$PATH" && f="$1" && shift && exec -a "$(basename "$f")" "$f" "$@" ) 2>&1 < /dev/null; }
    ( PATH="$W/own/first:$PATH"; naab-gov ); [ -e "$W/own/started" ] && control=1 || control=0; rm -f "$W/own/started"
    a="$(by_name "$NAAB" build bots/ask.naab -o "$W/own/app")"; ra=$?
    b="$(by_name "$GOV" explain bots/ask.naab --no-model)"; rb=$?
    c="$(by_name "$GOV" contracts bots/ask.naab)"; rc=$?
    if [ "$control/$ra/$rb/$rc" = 1/0/0/0 ] && [ -f "$W/own/app" ] && [ ! -e "$W/own/started" ]; then
        pass BA-36 "build, explain and contracts start their own file again, not another of its name"
    else fail BA-36 "control $control, build $ra, explain $rb, contracts $rc, the other started: $([ -e "$W/own/started" ] && echo yes || echo no)" "$a
$b
$c"; fi
fi

# ---- BA-37 --------------------------------------------------------------
# Windows replaces no program file that something has open, and one that has just
# run can stay open for a moment (A418). The app here ends when its line comes: half
# a second after build has its new file ready, or only when build has given up.
busy() { # NAME YES|NO -- does it end while build waits? -> BRC, BERR, OUT of what is there then
    local d="$W/$1" i
    project "$1" '{"mode":"enforce","security":{"sandbox_level":"elevated"}}'
    printf 'use io\nmain { io.write_error("up") io.read_line() }\n' > "$d/p/bots/ask.naab"; build "$1"
    printf 'main { print("the new one") }\n' > "$d/p/bots/ask.naab"; mkdir -p "$d/u"
    { for i in $(seq 600); do
          [ ! -e "$d/built" ] || break
          if [ "$2" = YES ] && compgen -G "$d/app$EXE.tmp-*" > /dev/null; then sleep 0.5; break; fi
          sleep 0.05
      done; echo; } | ( cd "$d/u" && timeout 60 "$d/app$EXE" ) > /dev/null 2> "$d/up" &
    for i in $(seq 200); do ! grep -q up "$d/up" 2>/dev/null || break; sleep 0.05; done
    build "$1"; : > "$d/built"; wait $!
    run_app "$1"
}
busy ends YES
if [ "$BRC|$OUT" = "0|the new one" ]; then pass BA-37 "build replaces an app that is just ending"
else fail BA-37 "build $BRC, then the app says: $OUT" "$BERR"; fi
if [ -n "$EXE" ]; then
    busy stays NO; left="$(ls "$W/stays" | grep -c 'tmp-')"
    if [ "$BRC|$left" = "4|0" ] && has "$ERR" up && has "$BERR" "cannot write"; then pass BA-37c "CONTROL: one that runs on stays as it is, and build says that it could not write"
    else fail BA-37c "build $BRC, files left: $left, then the app says: $OUT$ERR" "$BERR"; fi
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]
