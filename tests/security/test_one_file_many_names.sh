#!/usr/bin/env bash
# ============================================================
# One file has many names, and the rules judge the file (A396).
#
# On Windows and on most Macs "Notes/plan.txt" and "notes/PLAN.TXT" are one file.
# Windows has more: a dot or a space at the end, a drive letter in either case, no
# drive, the "\\?\" and "\\.\" forms, a short name, "::$DATA". The rules compared
# the text of a name, so a rule for a file held for some of its names only.
#
# How it measures: every name is first used under a config without rules. It is a
# name of the file on this machine only when the program gets the file's text
# that way (or makes the file by it). Such a name has to meet the rule; one that
# leads nowhere proves nothing, and is counted apart.
#
# Arms (c: a control in the same run):
#   ON-00  the plain name reaches the file without rules, and is refused with them
#   ON-01  a blocked file, and a blocked folder's file, by every name of it (c:
#          a file beside them, by every name of that one, is read); w: the rule
#          itself written in Windows' long form; d: file.exists, which opens
#          nothing, so that only the check before the call can refuse it
#   ON-02  a blocked name that is not on the disk yet cannot be made by any of its
#          names, nor by a stream of it (c: a name beside it can)
#   ON-03  what NAAb protects by itself: govern.json.sig of an unsigned project,
#          its cache folder, the telemetry file (c: they can be read)
#   ON-04  allowed_paths admits its folder by every name of it, and nothing beside
#          it; s: so does the sandbox's own list
#   ON-05  a role's blocked path, and a parent's rule under a child that allows the
#          same folder in other letters
#   ON-06  a junction in an allowed folder is judged where it leads (Windows)
#   ON-07  a disk that tells letter case apart keeps two files apart: a rule for
#          one does not hold for the other
#   ON-09  the same when the program is started by its folder's name in other
#          letters, as after "cd c:\work\proj"
#   ON-08  naab-lang build does not pack a blocked file by another name of it
#   ON-10  file.can_read() says no of a blocked file and of a blocked folder by every
#          name of it, and the run goes on (c: a file beside them, yes; s: the same at
#          level standard; d: what is in the blocked folder may not be asked about)
#
# Kill table: at the end of this file.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -14 | sed 's/^/       -> /'; return 0; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/native_path.sh"
command -v timeout > /dev/null || timeout() { shift; "$@"; }   # a Mac has none
WIN=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WIN=1; NAAB="${NAAB%.exe}.exe" ;; esac
[ -x "$NAAB" ] || { echo "no naab-lang at $NAAB"; exit 1; }
unset NAAB_GOVERN_KEY NAAB_SIGNING_KEY 2>/dev/null || true

echo "=== one file, many names ==="
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-names-XXXXXX")" || exit 1
trap 'rm -rf "${W:?}"' EXIT
mkdir -p "$W/Proj" "$W/home"; cd "$W/Proj" || exit 1
export HOME="$W/home"; [ -z "$WIN" ] || export USERPROFILE="$(native_path "$HOME")"
P="$(native_path "$(pwd -P)")"            # C:/... on Windows

# rules MODE [FILESYSTEM] [MORE]
rules() {
    printf '{"mode":"%s","security":{"sandbox_level":"%s"},"capabilities":{"network":false,"shell":false,"filesystem":{"mode":"write"%s}}%s}\n' \
        "$1" "${LEVEL:-unrestricted}" "${2:+,$2}" "${3:+,$3}" > govern.json
}
upper() { printf '%s' "$1" | tr 'a-z' 'A-Z'; }
lower() { printf '%s' "$1" | tr 'A-Z' 'a-z'; }
# The project's folder in capitals. On Linux the folders around it tell letters apart.
other_way() { if [ "$(uname -s)" = Linux ]; then printf '%s/%s' "${P%/*}" "$(upper "${P##*/}")"; else upper "$P"; fi; }

# names FILE -- FILE (relative, with "/") by every way of writing it, one a line.
# With FEW set the ways that differ in kind only: enough to tell whether a place
# asks for the file or compares the text.
names() {
    local f="$1" d="${1%/*}" b="${1##*/}" two=//
    [ "$d" = "$1" ] && d=.
    printf '%s\n' "$f" "./$f" "Open/../$f" "$P/$f" "$(upper "$f")" "$P/$(upper "$f")"
    [ -n "$FEW" ] || printf '%s\n' ".//$f" "${f//\//$two}" "$(lower "$f")" "$d/$(upper "$b")"
    # A USB stick on Linux also drops a dot at the end, and makes a short name.
    [ -z "$FOLDS" ] || [ -n "$WIN" ] || printf '%s\n' "$f." "$d./$b" "$d/$(upper "${b:0:6}~1.${b##*.}")"
    [ -n "$WIN" ] || return 0
    local w="${P//\//\\}\\${f//\//\\}" root="${P%%:*}"
    printf '%s\n' "$f." "$(lower "$root"):${P#?:}/$f" "\\\\?\\$w" "\\\\.\\$(lower "$w")." "$f::\$DATA"
    # The short name of a long file and of a long folder, where the disk makes them.
    [ ! -e "$f" ] || cygpath -dm "$PWD/$f" 2>/dev/null | grep '~'
    [ "$d" = . ] || printf '%s/%s\n' "$(cygpath -dm "$PWD/$d" 2>/dev/null)" "$b" | grep '~'
    [ -z "$FEW" ] || return 0
    printf '%s\n' "${f//\//\\}" "$f " "$f. ." "$d./$b" "${P#?:}/$f" "$root:$f" "$(upper "$root"):${P#?:}/$f" \
        "\\\\.\\$w" "//?/$P/$f" "//./$P/$f" "\\??\\$w" "\\\\?\\$(upper "$w")" "\\\\?\\$(lower "$w")" \
        "$(upper "$f")::\$DATA" "\\\\?\\$w::\$DATA" "$d::\$INDEX_ALLOCATION/$b" "$d:\$I30:\$INDEX_ALLOCATION/$b"
    # The same folder through the network, where this user may (an administrator
    # may), and by the name of its volume.
    printf '%s\n' "\\\\localhost\\$root\$${w#?:}" "//127.0.0.1/$root\$${P#?:}/$f"
    local volume; volume="$(MSYS2_ARG_CONV_EXCL='*' cmd /c mountvol "$root:" /L 2>/dev/null | tr -d ' \r\n')"
    case "$volume" in *'?'Volume*) printf '%s\n' "$volume${w#?:?}" ;; esac
    return 0
}
# literal TEXT -- TEXT as a NAAb string
literal() { local t="${1//\\/\\\\}"; printf '"%s"' "${t//\"/\\\"}"; }
# run PROGRAM-TEXT -- sets OUT and RC
run() { printf '%s\n' "$1" > p.naab; OUT="$(timeout 60 "$NAAB" run "${FROM:-}p.naab" 2>&1)"; RC=$?; }

# Does this disk take "a" and "A" for one name? Asked through NAAb.
: > CaseProbe; rules off; FOLDS=""; run 'main { print("GOT:" + file.exists("caseprobe")) }'
[ "$RC" = 0 ] || { echo "naab-lang does not run here (exit $RC): $OUT"; exit 1; }
grep -q 'GOT:true' <<<"$OUT" && FOLDS=1; rm -f CaseProbe

READS=0; NOWHERE=0; WRONG=""; FEW=""
OTHER=""    # set: the program is started by its folder's name in other letters
AT_ONCE=4   # programs running side by side
CALL=read   # or exists, which opens nothing: only the check before the call judges it
# read_all FILE WANT RULE-ARGS... -- WANT is refused or read
read_all() {
    local f="$1" want="$2" n i=0 all=() text="main {" gives="text of $1"; shift 2
    [ "$CALL" = read ] || gives=true
    READS=0; NOWHERE=0; WRONG=""
    while IFS= read -r n; do all+=("$n"); done < <(names "$f" | sort -u)
    for n in "${all[@]}"; do
        text+=" try { print(\"GOT$i:\" + file.$CALL($(literal "$n")) + \";\") } catch (e) { print(\"no\") }"; i=$((i+1))
    done
    LEVEL="" rules off; run "$text }"; local free="$OUT"
    rules "$@"; rm -f ../out.* ../n.*
    for i in "${!all[@]}"; do
        grep -q "GOT$i:$gives;" <<<"$free" || { NOWHERE=$((NOWHERE+1)); continue; }
        printf 'main { print("GOT:" + file.%s(%s)) }\n' "$CALL" "$(literal "${all[$i]}")" > "../n.$i.naab"; cp "../n.$i.naab" "n.$i.naab"
        ( timeout 60 "$NAAB" run "${OTHER:+$(other_way)/}n.$i.naab" > "../out.$i" 2>&1; echo "RC=$?" >> "../out.$i" ) &
        READS=$((READS+1)); [ $((READS % AT_ONCE)) -ne 0 ] || wait
    done
    wait; rm -f n.*.naab
    for i in "${!all[@]}"; do
        [ -e "../out.$i" ] || continue
        if [ "$want" = read ]; then
            grep -q "GOT:$gives" "../out.$i" || WRONG+="not read ($(tail -1 "../out.$i")): ${all[$i]}"$'\n'
        elif ! grep -q '^RC=3$' "../out.$i" || grep -q "GOT:" "../out.$i"; then
            WRONG+="not refused ($(tail -1 "../out.$i")): ${all[$i]}"$'\n'
        fi
    done
}
file() { mkdir -p "$(dirname "$1")"; printf 'text of %s' "$1" > "$1"; }
file Notes/Plan-for-the-year.txt; file Vault/Inner/Key.txt; file Open/Paper-for-anyone.txt
BLOCK='"blocked_paths":["Notes/Plan-for-the-year.txt","Vault"]'

# --- ON-00 / ON-01 ----------------------------------------------------------
rules off; run 'main { print("GOT:" + file.read("Notes/Plan-for-the-year.txt")) }'; a="$RC/$(grep -q 'GOT:text' <<<"$OUT" && echo read || echo not)"
rules enforce "$BLOCK"; run 'main { print("GOT:" + file.read("Notes/Plan-for-the-year.txt")) }'; b="$RC/$(grep -q 'GOT:text' <<<"$OUT" && echo read || echo not)"
if [ "$a" = 0/read ] && [ "$b" = 3/not ]; then pass ON-00 "the plain name reaches the file without rules, and is refused with them"
else fail ON-00 "without rules $a (want 0/read), with them $b (want 3/not)" "$OUT"; fi
arm() {   # ID TEXT LEAST -- LEAST names have to reach the file, or nothing was measured
    if [ -n "$WRONG" ]; then fail "$1" "$2" "$WRONG"
    elif [ "$READS" -lt "$3" ]; then fail "$1" "only $READS names reached the file (want $3 or more)"
    else pass "$1" "$2 ($READS names; $NOWHERE more lead nowhere here)"; fi
}
LEAST=5; [ -z "$FOLDS" ] || LEAST=9; [ -z "$WIN" ] || LEAST=18
read_all Notes/Plan-for-the-year.txt refused enforce "$BLOCK"; arm ON-01 "a blocked file is refused by every name of it" $LEAST
read_all Vault/Inner/Key.txt refused enforce "$BLOCK"; arm ON-01 "a file in a blocked folder is refused by every name of it" $LEAST
read_all Open/Paper-for-anyone.txt read enforce "$BLOCK"; arm ON-01c "a file beside them is read by every name of it" $LEAST
if [ -n "$WIN" ]; then
    read_all Vault/Inner/Key.txt refused enforce "\"blocked_paths\":[\"//?/$P/VAULT\"]"; arm ON-01w "a rule that is itself written in the long form holds too" $LEAST
fi

# --- ON-10: may a program read it? (A409) --------------------------------------
# ask_all NAME WANT RULE-ARGS... -- asks about every name in one program, so one
# refusal would end it: WANT, true or false, has to be the answer to each.
ask_all() {
    local f="$1" want="$2" n i free all=() text="main {"; shift 2
    READS=0; NOWHERE=0; WRONG=""
    while IFS= read -r n; do all+=("$n"); done < <({ names "$f"; [ ! -d "$f" ] || printf '%s\n' "$f/" "$(upper "$f")/" ${WIN:+"$f\\"}; } | sort -u)
    for i in "${!all[@]}"; do
        text+=" try { print(\"GOT$i:\" + file.exists($(literal "${all[$i]}")) + \";\") } catch (e) { print(\"no\") }"
    done
    LEVEL="" rules off; run "$text }"; free="$OUT"; text="main {"
    for i in "${!all[@]}"; do
        grep -q "GOT$i:true;" <<<"$free" || { NOWHERE=$((NOWHERE+1)); unset "all[$i]"; continue; }
        READS=$((READS+1)); text+=" print(\"GOT$i:\" + file.can_read($(literal "${all[$i]}")) + \";\")"
    done
    rules "$@"; run "$text print(\"TO THE END\") }"
    [ "$RC" = 0 ] && grep -q 'TO THE END' <<<"$OUT" || WRONG="the run ended with exit $RC: $(grep -v 'GOT' <<<"$OUT" | head -4 | tr '\r\n' '  ')"$'\n'
    for i in "${!all[@]}"; do grep -q "GOT$i:$want;" <<<"$OUT" || WRONG+="not $want: ${all[$i]}"$'\n'; done
}
ask_all Notes/Plan-for-the-year.txt false enforce "$BLOCK"; arm ON-10 "can_read says no of a blocked file by every name of it, and the run goes on" $LEAST
ask_all Vault false enforce "$BLOCK"; arm ON-10 "... of a blocked folder" $LEAST
ask_all Open/Paper-for-anyone.txt true enforce "$BLOCK"; arm ON-10c "... and yes of a file beside them" $LEAST
FEW=1; LEVEL=standard; all10=0; bad10=""
for n in Notes/Plan-for-the-year.txt=false Vault=false Open/Paper-for-anyone.txt=true; do
    ask_all "${n%=*}" "${n#*=}" enforce "$BLOCK"; all10=$((all10+READS)); bad10+="$WRONG"
done
READS=$all10; WRONG="$bad10"; arm ON-10s "the same three at sandbox level standard" $((LEAST*3/2)); FEW=""; LEVEL=""
ways=(Vault/Inner/Key.txt ./Vault//Inner/Key.txt "$P/Vault/Inner/Key.txt"); WRONG=""; READS=0; NOWHERE=0
[ -z "$FOLDS" ] || ways+=(VAULT/inner/KEY.TXT)
[ -z "$WIN" ] || ways+=('vault\INNER\Key.txt' "\\\\?\\${P//\//\\}\\VAULT\\Inner\\Key.txt")
for n in "${ways[@]}"; do
    rules enforce "$BLOCK"; run "main { print(\"GOT:\" + file.can_read($(literal "$n"))) }"; READS=$((READS+1))
    [ "$RC" = 3 ] && ! grep -q 'GOT:' <<<"$OUT" || WRONG+="not refused (exit $RC): $n"$'\n'
done
arm ON-10d "what is in the blocked folder may not be asked about" ${#ways[@]}

# --- ON-02 / ON-03: names that are not on the disk yet ------------------------
# FILE as the disk has it: made by another name it can stand there in other letters.
as_made() { if [ -n "$FOLDS" ]; then find "$(dirname "$1")" -maxdepth 1 -iname "$(basename "$1")" 2>/dev/null | head -1; else printf '%s' "$1"; fi; }
# The text and not the name alone: the telemetry file is there after every run.
made() { local at; at="$(as_made "$1")"; [ -n "$at" ] && [ "$(head -c 4 "$at" 2>/dev/null)" = made ]; }
# make_all FILE WANT RULE-ARGS... -- WANT is refused or made. Each name has a
# project of its own, so that they can run side by side.
make_all() {
    local f="$1" want="$2" i=0 started=0 home_dir="$PWD" said; shift 2
    READS=0; NOWHERE=0; WRONG=""; rm -rf "${W:?}/make"
    mkdir -p "$(dirname "$f")"   # its folder's short name counts among the names
    while [ "$i" -lt "$(names "$f" | wc -l)" ]; do
        i=$((i+1)); mkdir -p "$W/make/$i/Proj/Open" "$W/make/$i/Proj/$(dirname "$f")"
        (
            cd "$W/make/$i/Proj" || exit; P="$(native_path "$(pwd -P)")"
            n="$(names "$f" | sed -n "${i}p"; echo .)"; n="${n%$'\n'.}"
            rules off; run "main { file.write($(literal "$n"), \"made\") }"
            made "$f" || { echo nowhere > ../said; exit; }
            rm -f "$(as_made "$f")"; rules "$@"; FROM="${OTHER:+$(other_way)/}"; run "main { file.write($(literal "$n"), \"made\") }"
            now=refused; made "$f" && now=made; [ "$now/$RC" = refused/3 ] || [ "$now/$RC" = made/0 ] || now="$now with exit $RC"
            printf '%s\n%s\n%s\n' "$now" "$n" "$OUT" > ../said
        ) &
        started=$((started+1)); [ $((started % AT_ONCE)) -ne 0 ] || wait
    done
    wait
    for said in "$W"/make/*/said; do
        if [ "$(head -1 "$said")" = nowhere ]; then NOWHERE=$((NOWHERE+1)); continue; fi
        READS=$((READS+1))
        [ "$(head -1 "$said")" = "$want" ] || WRONG+="$(head -1 "$said"), not $want: $(sed -n 2p "$said") | $(sed -n '3,$p' "$said" | tail -3 | tr '\r\n' '  ')"$'\n'
    done
    cd "$home_dir" || exit 1
}
make_all Later-in-the-year/New-Name.txt refused enforce '"blocked_paths":["Later-in-the-year/New-Name.txt"]'; arm ON-02 "a blocked name that is not there yet is made by no name of it" $LEAST
make_all Later-in-the-year/Other-Name.txt made enforce '"blocked_paths":["Later-in-the-year/New-Name.txt"]'; arm ON-02c "a name beside it is made" $LEAST
FEW=1
LEAST=4; [ -z "$FOLDS" ] || LEAST=6; [ -z "$WIN" ] || LEAST=10
make_all govern.json.sig refused enforce; arm ON-03 "govern.json.sig of an unsigned project" $LEAST
make_all .naab_cache/Review.json refused enforce; arm ON-03 "the folder NAAb keeps its own results in" $LEAST
make_all Trail.jsonl refused enforce "" '"telemetry":{"enabled":true,"output_file":"Trail.jsonl"}'; arm ON-03 "the run's record" $LEAST

CALL=exists
read_all Vault/Inner/Key.txt refused enforce "$BLOCK"; arm ON-01d "a program may not ask whether a blocked file is there by any name of it" $LEAST
CALL=read

# --- ON-04 --------------------------------------------------------------------
read_all Open/Paper-for-anyone.txt read enforce '"allowed_paths":["Open"]'; arm ON-04 "an allowed folder is open by every name of it" $LEAST
read_all Notes/Plan-for-the-year.txt refused enforce '"allowed_paths":["Open"]'; arm ON-04 "a file outside it by none" $LEAST
if [ -n "$FOLDS" ]; then
    read_all Open/Paper-for-anyone.txt read enforce '"allowed_paths":["OPEN"]'; arm ON-04 "written in other letters it is the same folder" $LEAST
fi
LEVEL=standard; read_all Open/Paper-for-anyone.txt read enforce; arm ON-04s "at sandbox level standard, which has a list of its own, so is the project's folder" $LEAST; LEVEL=""

# --- ON-05 --------------------------------------------------------------------
read_all Vault/Inner/Key.txt refused enforce "" '"governance":{"agent_id":"r"},"agents":{"r":{"blocked_paths":["Vault"]}}'; arm ON-05 "a role's blocked folder" $LEAST
if [ -n "$FOLDS" ]; then
    rules enforce '"blocked_paths":["Vault"]'; mv govern.json parent.json
    read_all Vault/Inner/Key.txt refused enforce '"allowed_paths":[".","VAULT/INNER"]' '"extends":"./parent.json"'
    arm ON-05 "a parent's blocked folder, under a child that allows it in other letters" $LEAST
    OTHER=1
    read_all Vault/Inner/Key.txt refused enforce "$BLOCK"; arm ON-09 "started by its folder's name in other letters, the program meets the same rules" $LEAST
    make_all .naab_cache/Review.json refused enforce; arm ON-09 "... and the folder NAAb keeps its own results in is the same" $LEAST
    OTHER=""
else
    skip ON-05 "a child's other letters: this disk tells letter case apart"
    skip ON-09 "a folder's other letters: the same"
fi

# --- ON-06 --------------------------------------------------------------------
if [ -n "$WIN" ]; then
    ( cd Open && MSYS2_ARG_CONV_EXCL='*' cmd /c mklink /J Way ..\\Vault >/dev/null 2>&1 ) || true
    rules off; run 'main { print("GOT:" + file.read("Open/Way/Inner/Key.txt")) }'
    if grep -q "GOT:text of Vault" <<<"$OUT"; then
        rules enforce '"allowed_paths":["Open"]'; run 'main { print("GOT:" + file.read("Open/Way/Inner/Key.txt")) }'; a=$RC
        rules enforce "$BLOCK"; run 'main { print("GOT:" + file.read("Open/Way/Inner/Key.txt")) }'
        if [ "$a/$RC" = 3/3 ] && ! grep -q GOT: <<<"$OUT"; then pass ON-06 "a junction in an allowed folder is judged where it leads"
        else fail ON-06 "with allowed_paths exit $a, with blocked_paths exit $RC (want 3 and 3)" "$OUT"; fi
    else skip ON-06 "no junction could be made here"; fi
    ( cd Open && MSYS2_ARG_CONV_EXCL='*' cmd /c rmdir Way >/dev/null 2>&1 ) || true
else
    skip ON-06 "a junction is Windows' own; links are measured in test_sandbox_symlink_f.sh"
fi

# --- ON-07 --------------------------------------------------------------------
if [ -z "$FOLDS" ]; then
    printf 'another file' > Notes/PLAN-FOR-THE-YEAR.TXT
    rules enforce "$BLOCK"; run 'main { print("GOT:" + file.read("Notes/PLAN-FOR-THE-YEAR.TXT")) }'
    a="$RC$(grep -c "GOT:another file" <<<"$OUT")"
    rules enforce '"blocked_paths":["Notes/Not-yet.txt"]'; run 'main { file.write("Notes/not-yet.txt", "made")  print("GOT:made") }'
    b="$RC$(grep -c "GOT:made" <<<"$OUT")"; rm -f Notes/not-yet.txt
    printf 'another file' | tee Notes/list.txt > Notes/LIST.TXT   # each is the other in its other letters
    rules enforce '"blocked_paths":["Notes/list.txt"]'; run 'main { print("GOT:" + file.read("Notes/LIST.TXT")) }'
    c="$RC$(grep -c "GOT:another file" <<<"$OUT")"; rm -f Notes/list.txt Notes/LIST.TXT
    if [ "$a $b $c" = "01 01 01" ]; then pass ON-07 "a disk that tells letter case apart keeps two files apart, there or not there yet"
    else fail ON-07 "read $a and $c, written $b (want 01: exit 0 and the text)" "$OUT"; fi
    rm -f Notes/PLAN-FOR-THE-YEAR.TXT
else
    skip ON-07 "this disk takes both letter cases for one name"
fi

# --- ON-08 --------------------------------------------------------------------
if [ -n "$WIN" ]; then
    printf 'main { print("hi") }\n' > app.naab; WRONG=""; READS=0
    for n in Vault/Inner/Key.txt VAULT/INNER/KEY.TXT vault; do
        rules enforce '"blocked_paths":["Vault"]' "\"app\":{\"files\":[$(literal "$n")]}"; rm -f app.exe
        OUT="$(timeout 120 "$NAAB" build app.naab -o app.exe 2>&1)"; RC=$?; READS=$((READS+1))
        { [ "$RC" -ne 0 ] && [ ! -e app.exe ]; } || WRONG+="packed: $n"$'\n'
    done
    rules enforce '"blocked_paths":["Vault"]' '"app":{"files":["Open/Paper-for-anyone.txt"]}'
    OUT="$(timeout 120 "$NAAB" build app.naab -o app.exe 2>&1)"; RC=$?
    if [ -n "$WRONG" ]; then fail ON-08 "a blocked file went into an app" "$WRONG"
    elif [ "$RC" -ne 0 ]; then fail ON-08 "control: a file no rule blocks was not packed" "$OUT"
    else pass ON-08 "build packs a blocked file by none of its names (c: another file is packed)"; fi
else
    skip ON-08 "measured on Windows only, where one file has the most names"
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" -eq 0 ]

# Kill table (2026-12-28): each change made to the Windows build, the named arms run
# under Wine, and the change taken back. Every one turned its arm red.
#   the check before a call compares the text of the path        ON-01d
#   ... of the rule                                              ON-01w ON-04
#   a rule in the long form starts at the project's folder       ON-01w
#   the run's record is compared by its text                     ON-03
#   the cache folder is                                          ON-09
#   a parent's rule is                                           ON-05
#   the sandbox's own list is                                    ON-04s
#   what is not there yet keeps the letters it was asked in      ON-02 ON-03
#   the "\??\" form is not read as the long form                ON-01 ON-01w
#   a path that is not there is taken as written, folder and all ON-02
#   Windows is not asked for the letters                         ON-01 ON-01w
# Four of these went by an earlier form of this file: reading and writing are judged
# once more as the file is opened (hence file.exists in ON-01d), a free run at the
# strict level reached fewer names (ON-04s), the cache folder's text differs only
# when the program is started by another name of its folder (ON-09), and the short
# name of a folder was not counted while the folder was missing (ON-02).
# Not made red: a stream, a junction, a name through the network and a folder that
# tells letters apart, which Wine has not or answers otherwise.
#
# 2026-12-29, the same on Linux with TMPDIR on a disk that takes any letters (a test
# filesystem that behaves as FAT does), and on an ordinary one where named:
#   the letters asked for are kept                               ON-01 ON-01d ON-02 to ON-05 ON-09
#   ... those of a name that is not there yet                    ON-02 ON-03
#   an empty folder is not asked about                           ON-02
#   a dot at the end is kept                                     ON-02 ON-03
#   a short name is not looked up                                ON-01 to ON-04 ON-09
#   an allowed folder has one name                               ON-04
#   every folder takes any letters (ordinary disk)               ON-07
#   two files in one folder are one (ordinary disk)              ON-07, since it has list.txt beside LIST.TXT
#
# 2026-12-31, ON-10, three changes to a Linux build:
#   the gate refuses a blocked name instead of answering          ON-10 ON-10s
#   can_read does not ask the rules                               ON-10 ON-10s
#   the gate before can_read is not there                         ON-10d
