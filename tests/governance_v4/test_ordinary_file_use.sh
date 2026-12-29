#!/usr/bin/env bash
# ============================================================
# test_ordinary_file_use.sh -- ordinary file use that must keep working when the
# readers are hardened.
#
# The readers behind file.*, io.*, csv.* and env.load_dotenv were moved onto one
# hardened reader (PR #457). Its suites check what must be refused; nothing
# checked what must still work, and things that worked on master (54092e0d) had
# stopped at 665b8fb9 (observed 2026-12-28, each run on both): a file over 64 MB
# could not be read, a copied script lost its permission to run, a blocked read
# was refused in a mode that only reports, a link inside the project could not
# be read, and `| head` killed the run. A refused read of a file with a second
# name was missing from the report.
#
#   OF-00  CONTROL  under enforce a blocked file is refused, exit 3: the rules
#                   these arms load do apply
#   OF-01  a 70 MB file: file.read, io.read_file and file.copy all work
#   OF-02  file.copy keeps the file's permissions (POSIX)
#   OF-03  mode audit: every reader reads the blocked file, and the finding is
#          reported -- once per reader, each its own program, so one refusal
#          cannot hide another
#   OF-04  mode off: the same reads run
#   OF-05  capabilities.filesystem.reject_hardlinks under enforce: the read is
#          refused, exit 3, and the JSON report counts it
#   OF-05c CONTROL  without the setting the same read runs
#   OF-05a the setting under mode audit: the read runs
#   OF-06  text a program wrote reads back as the same text through every
#          reader (on Windows a write puts CR LF in the file)
#   OF-07  a link to a file of the project: io.read_file, csv.read and file.copy
#          follow it, and a copy onto itself is still an error
#   OF-07c CONTROL  the same link to a blocked file is refused by each
#   OF-08  a program whose output is cut off (`naab-lang p.naab | head -1`) runs
#          to its end instead of being killed by the closed pipe
#
#   OF-09  Python is started by the main thread, also when the first block is an
#          async fn's, in the program or in a module it imports
#   OF-10  `cmd | naab-lang p.naab`: io.read_file("/dev/stdin") reads the text
#   OF-11  a rule that names one file: every reader reads it, by either spelling
#   OF-11c CONTROL  the file beside it is refused, and so is a link put in the place
#          of the one it names, where links may not be followed (A403)
# OF-05/05a are UNMEASURABLE on a build that does not know the setting.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
NAAB="${NAAB_UNDER_TEST:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS [$1] $2"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL [$1] $2"; echo "       -> ${3:-}"; FAIL=$((FAIL + 1)); }
unm()  { echo "  UNMEASURABLE [$1] $2"; SKIP=$((SKIP + 1)); }

if [ ! -x "$NAAB" ] && [ ! -x "$NAAB.exe" ]; then
    echo "  FAIL [OF-00] $NAAB not built"; exit 1
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/ordinary-XXXXXX")"
trap 'rm -rf "$W"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WIN=1 ;; *) WIN=0 ;; esac

# project NAME MODE FILESYSTEM-JSON BODY -- one directory, one program
project() {
    D="$W/$1"; mkdir -p "$D"
    printf '{"mode":"%s","security":{"sandbox_level":"elevated"},"capabilities":{"filesystem":%s}}\n' \
        "$2" "$3" > "$D/govern.json"
    printf 'use file\nuse io\nuse csv\nuse env\nmain {\n%s\n    print("DONE")\n}\n' "$4" > "$D/p.naab"
}
run() { OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab "$@" 2>&1)"; RC=$?; }
tail_of() { tail -3 <<<"$OUT" | tr '\n' ' ' | cut -c1-240; }

echo "=== Ordinary file use ==="
BLOCK='{"mode":"write","blocked_paths":["private"]}'
OPEN='{"mode":"write"}'
private() { mkdir -p "$D/private"; printf 'k,v\nA=1,2\n' > "$D/private/f.txt"; }

project c00 enforce "$BLOCK" '    print(file.read("private/f.txt"))'; private; run
if [ "$RC" -eq 3 ] && ! grep -q '^DONE' <<<"$OUT"; then
    pass OF-00 "CONTROL: under enforce the blocked file is refused, exit 3"
else fail OF-00 "the rules these arms load do not apply (exit $RC)" "$(tail_of)"; fi

# --- OF-01 ---------------------------------------------------------------
big() { head -c 70000000 /dev/zero | tr '\0' 'a' > "$D/big.txt"; }
project c01 enforce "$OPEN" '    print("A " + string(len(file.read("big.txt"))))
    print("B " + string(len(io.read_file("big.txt"))))
    file.copy("big.txt", "copy.txt")
    print("C " + string(file.size("copy.txt")))'; big; run
if [ "$RC" -eq 0 ] && grep -q '^A 70000000' <<<"$OUT" && grep -q '^B 70000000' <<<"$OUT" \
    && grep -q '^C 70000000' <<<"$OUT"; then
    pass OF-01 "a 70 MB file is read by file.read and io.read_file, and copied"
else fail OF-01 "a 70 MB file cannot be used (exit $RC)" "$(grep -E '^[ABC] |rror|xceeds' <<<"$OUT" | head -3 | tr '\n' ' ' | cut -c1-240)"; fi
rm -f "$D/big.txt" "$D/copy.txt"

# --- OF-02 ---------------------------------------------------------------
if [ "$WIN" -eq 1 ]; then unm OF-02 "Windows files have no permission bits to keep"
else
    project c02 enforce "$OPEN" '    file.copy("tool.sh", "copy.sh")'
    printf '#!/bin/sh\necho ran\n' > "$D/tool.sh"; chmod 755 "$D/tool.sh"; run
    if [ "$RC" -eq 0 ] && [ -x "$D/copy.sh" ] && cmp -s "$D/tool.sh" "$D/copy.sh"; then
        pass OF-02 "a copied script can still be run"
    else fail OF-02 "file.copy lost the permission to run (exit $RC)" "$(ls -l "$D" | tail -3 | cut -c1-90 | tr '\n' ' ')"; fi
fi

# --- OF-03 / OF-04 ---------------------------------------------------------
reader() {  # reader NAME -> the statement that reads private/f.txt with it
    case "$1" in
        file.read)        echo '    let x = file.read("private/f.txt")' ;;
        file.read_lines)  echo '    let x = file.read_lines("private/f.txt")' ;;
        file.copy)        echo '    file.copy("private/f.txt", "out.txt")' ;;
        file.list_dir)    echo '    let x = file.list_dir("private")' ;;
        io.read_file)     echo '    let x = io.read_file("private/f.txt")' ;;
        csv.read)         echo '    let x = csv.read("private/f.txt")' ;;
        env.load_dotenv)  echo '    env.load_dotenv("private/f.txt")' ;;
    esac
}
READERS="file.read file.read_lines file.copy file.list_dir io.read_file csv.read env.load_dotenv"
for m in audit off; do
    [ "$m" = audit ] && id=OF-03 || id=OF-04
    bad=""
    for r in $READERS; do
        project "$m-$r" "$m" "$BLOCK" "$(reader "$r")"; private; run
        [ "$RC" -eq 0 ] && grep -q '^DONE' <<<"$OUT" || bad="$bad $r(exit $RC)"
        if [ "$m" = audit ] && ! grep -q 'AUDIT' <<<"$OUT"; then bad="$bad $r(not reported)"; fi
    done
    if [ -z "$bad" ]; then pass "$id" "mode $m: all 7 readers read the blocked file"
    else fail "$id" "mode $m only reports, but these stopped the program" "$bad"; fi
done

# --- OF-05 ---------------------------------------------------------------
HL='{"mode":"write","reject_hardlinks":true}'
two_names() { echo hello > "$D/a.txt"; ln "$D/a.txt" "$D/b.txt" 2>/dev/null; }
project c05c enforce "$OPEN" '    print("GOT " + file.read("b.txt"))'
if ! two_names; then
    for i in OF-05c OF-05 OF-05a; do unm "$i" "this file system makes no hard links"; done
else
    run
    if [ "$RC" -eq 0 ] && grep -q '^GOT hello' <<<"$OUT"; then pass OF-05c "CONTROL: without the setting the read runs"
    else fail OF-05c "a file with two names cannot be read without the setting (exit $RC)" "$(tail_of)"; fi
    project c05 enforce "$HL" '    print("GOT " + file.read("b.txt"))'; two_names
    run --governance-report rep.json
    if grep -q 'reject_hardlinks" is not a setting' <<<"$OUT"; then
        unm OF-05 "this build does not know reject_hardlinks"; unm OF-05a "this build does not know reject_hardlinks"
    else
        n="$(python3 -c 'import json,sys
print(json.load(sys.stdin.buffer)["summary"]["failed_hard"], end="")' < "$D/rep.json" 2>/dev/null)"
        if [ "$RC" -eq 3 ] && ! grep -q '^GOT' <<<"$OUT" && [ "${n:-0}" -ge 1 ] 2>/dev/null; then
            pass OF-05 "reject_hardlinks refuses the read and the report counts it"
        else fail OF-05 "exit $RC, and the report counts ${n:-no} hard refusals" "$(tail_of)"; fi
        project c05a audit "$HL" '    print("GOT " + file.read("b.txt"))'; two_names; run
        if [ "$RC" -eq 0 ] && grep -q '^GOT hello' <<<"$OUT"; then pass OF-05a "mode audit: the read runs under reject_hardlinks"
        else fail OF-05a "mode audit refused the read (exit $RC)" "$(tail_of)"; fi
    fi
fi

# --- OF-06 ---------------------------------------------------------------
project c06 enforce "$OPEN" '    let t = "one\ntwo\n"
    file.write("t.txt", t)
    io.write_file("u.txt", t)
    print("A " + string(file.read("t.txt") == t))
    print("B " + string(io.read_file("u.txt") == t))
    print("C " + string(file.read_lines("t.txt")[1] == "two"))'; run
if [ "$RC" -eq 0 ] && grep -q '^A true' <<<"$OUT" && grep -q '^B true' <<<"$OUT" && grep -q '^C true' <<<"$OUT"; then
    pass OF-06 "text a program wrote reads back as the same text"
else fail OF-06 "text changed between writing and reading (exit $RC)" "$(grep -E '^[ABC] |rror' <<<"$OUT" | tr '\n' ' ' | cut -c1-200)"; fi

# --- OF-07 ---------------------------------------------------------------
if [ "$WIN" -eq 1 ]; then unm OF-07 "Windows makes links only with a special right"; unm OF-07c "as OF-07"
else
    linked() { printf 'k,v\n1,2\n' > "$D/real.txt"; ln -s "$1" "$D/link.txt"; }
    link_use() {
        case "$1" in
            io.read_file) echo '    let x = io.read_file("link.txt")' ;;
            csv.read)     echo '    let x = csv.read("link.txt")' ;;
            file.copy)    echo '    file.copy("link.txt", "out.txt")' ;;
        esac
    }
    bad=""
    for r in io.read_file csv.read file.copy; do
        project "ln-$r" enforce "$OPEN" "$(link_use "$r")"; linked real.txt; run
        [ "$RC" -eq 0 ] && grep -q '^DONE' <<<"$OUT" || bad="$bad $r(exit $RC)"
    done
    project ln-self enforce "$OPEN" '    file.copy("real.txt", "real.txt")'; linked real.txt; run
    if [ "$RC" -eq 0 ] || [ ! -s "$D/real.txt" ]; then bad="$bad copy-onto-itself(exit $RC)"; fi
    if [ -z "$bad" ]; then pass OF-07 "a link inside the project is followed; a copy onto itself is an error and loses nothing"
    else fail OF-07 "links in the project stopped working" "$bad"; fi
    bad=""
    for r in io.read_file csv.read file.copy; do
        project "lb-$r" enforce "$BLOCK" "$(link_use "$r")"; private; linked private/f.txt; run
        [ "$RC" -eq 3 ] && ! grep -q '^DONE' <<<"$OUT" && [ ! -e "$D/out.txt" ] || bad="$bad $r(exit $RC)"
    done
    if [ -z "$bad" ]; then pass OF-07c "CONTROL: a link to a blocked file is refused by each, exit 3"
    else fail OF-07c "a link to a blocked file was read" "$bad"; fi
fi

# --- OF-08 ---------------------------------------------------------------
if [ "$WIN" -eq 1 ]; then unm OF-08 "Windows has no such signal"
else
    project c08 enforce "$OPEN" '    let i = 0
    while i < 20000 { print("line " + string(i))
        i = i + 1 }
    file.write("finished.txt", "yes")'
    # GitHub starts a suite with SIGPIPE ignored, which naab-lang keeps: start it
    # with the default, as a terminal does.
    RC="$(cd "$D" && python3 -c '
import signal, subprocess, sys
signal.signal(signal.SIGPIPE, signal.SIG_DFL)
p = subprocess.Popen([sys.argv[1], "p.naab"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, restore_signals=True)
p.stdout.readline(); p.stdout.close(); print(p.wait(60), end="")' "$NAAB" 2>&1)"
    if [ -e "$D/finished.txt" ]; then pass OF-08 "a run whose output is cut off reaches its end"
    else fail OF-08 "the closed pipe ended the run (status $RC)" ""; fi
fi

# --- OF-09 ---------------------------------------------------------------
# signal.signal() works on one thread only, the one that started Python.
if [ "$WIN" -eq 1 ]; then unm OF-09 "Python runs as a separate program here"
else
    ask='<<python
import signal
try:
    signal.signal(signal.SIGUSR2, signal.SIG_DFL)
    where = "OWNER"
except ValueError:
    where = "OTHER"
where
>>'
    for use in main async module; do
        project "c09-$use" audit "$OPEN" ''
        case "$use" in
            main)   printf 'main {\n    let w = %s\n    print("HERE:" + w)\n}\n' "$ask" > "$D/p.naab" ;;
            async)  printf 'async fn ask() {\n    let w = %s\n    return w\n}\nmain {\n    let w = await ask()\n    print("HERE:" + w)\n}\n' "$ask" > "$D/p.naab" ;;
            module) printf 'async fn inner() {\n    let w = %s\n    return w\n}\nexport fn ask() {\n    return await inner()\n}\n' "$ask" > "$D/m.naab"
                    printf 'import "./m.naab" as m\nmain {\n    let w = m.ask()\n    print("HERE:" + w)\n}\n' > "$D/p.naab" ;;
        esac
        run; eval "GOT_$use=\"\$(grep -o 'HERE:[A-Z]*' <<<\"\$OUT\")\""
    done
    if [ "$GOT_main" != HERE:OWNER ]; then unm OF-09 "a block in main did not own Python: '$GOT_main' $(tail -1 <<<"$OUT")"
    elif [ "$GOT_async" = HERE:OTHER ] && [ "$GOT_module" = HERE:OTHER ]; then
        pass OF-09 "Python belongs to the main thread, also when an async fn's block is the first"
    else fail OF-09 "a side thread started Python (async: '$GOT_async', in a module: '$GOT_module')" ""; fi
fi

# --- OF-10 ---------------------------------------------------------------
if [ "$WIN" -eq 1 ]; then unm OF-10 "Windows has no /dev/stdin"
else
    project c10 off "$OPEN" '    print("GOT " + io.read_file("/dev/stdin"))'
    A="$(cd "$D" && echo handed-over | timeout 60 "$NAAB" p.naab 2>&1)"
    B="$(cd "$D" && (sleep 1; echo later) | timeout 60 "$NAAB" p.naab 2>&1)"
    if grep -q '^GOT handed-over' <<<"$A" && grep -q '^GOT later' <<<"$B"; then
        pass OF-10 "text piped to a program is read, also when it comes a second later"
    else fail OF-10 "text piped to a program cannot be read" "$(grep -E 'GOT|rror' <<<"$A$B" | head -2)"; fi
fi

# --- OF-11 ---------------------------------------------------------------
ONE='{"mode":"read","allow_symlinks":false,"allowed_paths":["in/one.txt"]}'
one() { project "one-$1" enforce "$ONE" "    print(\"GOT \" + string($2))"; mkdir "$D/in"; printf 'k,v\n1,2\n' | tee "$D/in/one.txt" > "$D/in/two.txt"; }
bad=""; i=0
for r in 'file.read("in/one.txt")' 'file.read("./in/one.txt")' 'file.read(env.get("PWD") + "/in/one.txt")' 'file.read_lines("in/one.txt")' 'io.read_file("in/one.txt")' 'csv.read("in/one.txt")'; do
    [ "$WIN" -eq 1 ] && [[ "$r" == *PWD* ]] && continue   # the shell's PWD is no Windows path
    i=$((i+1)); one $i "$r"; run
    [ "$RC" -eq 0 ] && grep -q '^GOT .*v' <<<"$OUT" || bad="$bad $r(exit $RC)"
done
if [ -z "$bad" ]; then pass OF-11 "a rule that names one file lets every reader read it"
else fail OF-11 "a file the rules name cannot be read" "$bad"; fi
one two 'file.read("in/two.txt")'; run; a="$RC/$(grep -c '^GOT' <<<"$OUT")"; b=link
if [ "$WIN" -eq 0 ]; then one link 'file.read("in/one.txt")'; ln -sf two.txt "$D/in/one.txt"; run; b="$RC/$(grep -c '^GOT' <<<"$OUT")"; fi
if [ "$a" = 3/0 ] && [[ "$b" == link || "$b" == [!0]*/0 ]]; then pass OF-11c "CONTROL: the file beside it is refused, and a link in its place"
else fail OF-11c "beside it $a (want 3/0), a link in its place $b (want a refusal)" "$(tail_of)"; fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $SKIP unmeasurable ==="
[ "$FAIL" -eq 0 ]
