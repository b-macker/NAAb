#!/usr/bin/env bash
# ============================================================
# Data files in a one-file app: "app": {"files": [...]} in govern.json (A395).
#
# naab-lang build packs what is listed. In the app the program reads the packed
# file under the name it had in the project, whatever lies under that name in the
# folder it is started in; and nothing can change it, there or in the project.
#
# Arms (c: a control in the same run):
#   AD-00  every function that reads a file, or asks about one, answers in the
#          app as in the project, with a different file of the same name beside it,
#          which stays as it was; AD-00s: the list is the engine's own
#   AD-01  a listed folder is the app's whole: the user's extra file in it is not
#          there; a folder with one listed file shows both sides' files (c: a
#          folder that is not listed is the user's); w: a file the program writes
#          beside a packed one lands in the user's folder, made when it is missing
#   AD-02  one file by every way of writing its name, and past a link the user
#          has under that name (c: the link leads elsewhere for a name not listed)
#   AD-03  no function that writes changes, moves or removes a listed file, in the
#          project and in the app; a second name of it and a folder that holds it
#          included (c: the same functions beside it)
#   AD-04  a Python block cannot write one, nor open one in an app, where it would
#          get the user's file (c: it reads it in the project, and gets the text
#          in both when it is given); m: nor rename the folder one is in (c)
#   AD-05  a shell block of the project cannot change one, under Landlock (c)
#   AD-06  the rules go on deciding who reads: a function without FS_READ, a role's
#          blocked path (c)
#   AD-07  what stops the build, each by name (c: the project without it)
#   AD-08  entries that are no name below the project: exit 4 in every run (c)
#   AD-09  hidden names in a listed folder stay out, and build says so; one that
#          is named goes in
#   AD-10  the same project in two folders gives the same bytes; without data files
#          an app has the format it had
#   AD-11  a changed byte stops the app; a changed file with its checksums put
#          right runs where no key is, and not where the author's is trusted
#   AD-12  inspect names each file with its size, and --show gives its bytes; so
#          does file.copy
#   AD-13  a file extended by the rules can list files too: read only in the
#          project, refused by build
#   AD-14  a data file with NAAb code in it is no module
#   AD-15  Windows and a Mac: letter case makes no second name; Windows: nor does "\"
#
# Kill table: at the end of this file.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
FORGE="$SCRIPT_DIR/../helpers/app_forge.py"
PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -14 | sed 's/^/       -> /'; printf '       out: %q\n' "${OUT:-}" | cut -c1-400; return 0; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/landlock.sh"
source "$SCRIPT_DIR/../helpers/python_embedded.sh"
EXE=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=.exe; NAAB="${NAAB%.exe}.exe" ;; esac
source "$SCRIPT_DIR/../helpers/native_path.sh"
unset NAAB_APP_INSPECT NAAB_GOVERN_KEY NAAB_SIGNING_KEY 2>/dev/null || true

echo "=== data files in an app ==="
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-appdata-XXXXXX")" || exit 1
trap 'chmod -R u+rwx "${W:?}" 2>/dev/null; rm -rf "${W:?}"' EXIT
export HOME="$W/home"; mkdir -p "$HOME"
[ -z "$EXE" ] || export USERPROFILE="$(native_path "$HOME")"

MAC=""; [ "$(uname -s)" != Darwin ] || MAC=1
if [ "$(uname -s)" != Linux ] && [ -z "$EXE$MAC" ]; then
    skip AD-00 "an app is made on Linux, Windows and macOS only"; echo "=== Results: 0 passed, 0 failed, 1 skipped ==="; exit 0
fi

LISTED='["data/prices.csv", "prompts/"]'
# rules [FILES] [MORE] -- a govern.json whose program may write below its folder
rules() {
    printf '{"mode":"enforce","security":{"sandbox_level":"unrestricted"},"capabilities":{"network":false,"shell":%s,"filesystem":{"mode":"write","allowed_paths":["."]}},"app":{"files":%s}%s}\n' \
        "${SHELL_ON:-false}" "${1:-$LISTED}" "${2:+,$2}"
}
# project NAME [FILES] [MORE] -- $W/NAME/p with one listed file, one listed folder and an unlisted neighbour of each
project() {
    local d="$W/$1/p"; mkdir -p "$d/data" "$d/prompts/deep" "$d/notes" "$W/$1/u"
    rules "${2:-}" "${3:-}" > "$d/govern.json"
    printf 'name,price\npear,3\n' > "$d/data/prices.csv"; echo "beside" > "$d/data/other.csv"
    echo "be brief" > "$d/prompts/a.md"; echo "be deep" > "$d/prompts/deep/b.md"; echo "AD_KEY_NAME=packed" > "$d/prompts/vars"
    echo "a note" > "$d/notes/n.md"
}
# yours NAME -- the user's folder with a file of every packed name, and one more
yours() {
    local d="$W/$1/u"; mkdir -p "$d/data" "$d/prompts/deep" "$d/notes"
    echo "YOURS,YOURS" > "$d/data/prices.csv"; echo YOURS > "$d/data/mine.csv"
    for f in a.md deep/b.md extra.md; do echo YOURS > "$d/prompts/$f"; done; echo "AD_KEY_NAME=YOURS" > "$d/prompts/vars"
    echo "YOURS note" > "$d/notes/n.md"
}
program() { cat > "$W/$1/p/ask.naab"; }
# Windows ends a line in "\r\n"; tr takes the "\r" out of every line.
heard() { OUT="$(tr -d '\r' < "$1.out")"; ERR="$(tr -d '\r' < "$1.err")"; }
build() {
    BOUT="$(cd "$W/$1/p" && timeout 60 "$NAAB" build ask.naab -o "$W/$1/app" 2> "$W/$1/build.err" < /dev/null)"; BRC=$?
    BERR="$(cat "$W/$1/build.err")"; BOUT="${BOUT//$'\r'/}"; BERR="${BERR//$'\r'/}"
}
in_app()    { (cd "$W/$1/u" && timeout 60 "$W/$1/app$EXE" > "$W/$1/run.out" 2> "$W/$1/run.err" < /dev/null); RC=$?; heard "$W/$1/run"; }
in_folder() { (cd "$W/$1/p" && timeout 60 "$NAAB" run ask.naab > "$W/$1/run.out" 2> "$W/$1/run.err" < /dev/null); RC=$?; heard "$W/$1/run"; }
has() { grep -qF -- "$2" <<<"$1"; }
sums() { (cd "$1" && find . -type f ! -path './.naab_cache/*' -exec cksum {} + | sort -k3); }

# ---- AD-00 --------------------------------------------------------------
# MODULE.FUNCTION<TAB>an expression that shows what it answers
READERS=$'file.read\tfile.read("data/prices.csv") + file.read("prompts/deep/b.md")
file.read_lines\tfile.read_lines("data/prices.csv")
file.exists\t[file.exists("data/prices.csv"), file.exists("prompts"), file.exists("prompts/gone.md")]
file.size\tfile.size("data/prices.csv")
file.list_dir\tfile.list_dir("prompts")
file.is_file\t[file.is_file("data/prices.csv"), file.is_file("prompts"), file.is_file("prompts/gone.md")]
file.is_dir\t[file.is_dir("data/prices.csv"), file.is_dir("prompts"), file.is_dir("data")]
file.is_symlink\tfile.is_symlink("data/prices.csv")
file.can_follow\tfile.can_follow("data/prices.csv")
file.can_read\t[file.can_read("data/prices.csv"), file.can_read("prompts"), file.can_read("prompts/gone.md")]
csv.read\tcsv.read("data/prices.csv")
csv.read_dict\tcsv.read_dict("data/prices.csv")
io.read_file\tio.read_file("prompts/a.md")
io.exists\t[io.exists("prompts/a.md"), io.exists("prompts/gone.md")]
io.list_dir\tio.list_dir("prompts/deep")
path.exists\t[path.exists("prompts/a.md"), path.exists("prompts/gone.md")]
path.resolve\tfile.read(path.resolve("prompts/a.md"))
env.load_dotenv\tvars()'
NAMED="$(cut -f1 <<<"$READERS" | sort)"
# The functions the engine gates as reads, from its own list. csv.load, read_file
# and open are names NAAb answers with advice.
GATED="$(python3 -I - "$REPO/src/runtime/governance_engine.cpp" <<'P'
import re, sys
t = open(sys.argv[1], encoding="utf-8").read()
t = t[t.index("GovernanceEngine::filesystemAccessMode("):]
t = t[:t.index("\n}\n")]
out = set()
for part in re.split(r'if \(module == ', t)[1:]:
    module = part[1:part.index('"', 1)]
    for m in re.finditer(r'if \(((?:method == "\w+"|\|\||\s)+)\) return "read"', part):
        out |= {module + "." + n for n in re.findall(r'"(\w+)"', m.group(1))}
sys.stdout.buffer.write("\n".join(sorted(out - {"csv.load", "csv.read_file", "csv.open"})).encode())
P
)"
if [ -n "$GATED" ] && [ "$GATED" = "$NAMED" ]; then pass AD-00s "the $(wc -l <<<"$NAMED") functions below are the ones the engine gates as reads"
else fail AD-00s "a function that reads has no case here, or the other way round" "$(diff <(echo "$GATED") <(echo "$NAMED"))"; fi

project all
{
    printf 'use file\nuse io\nuse csv\nuse path\nuse env\n'
    printf 'fn vars() { env.load_dotenv("prompts/vars") return env.get("AD_KEY_NAME") }\nmain {\n'
    while IFS=$'\t' read -r name expression; do printf '    print("%s: " + %s)\n' "$name" "$expression"; done <<<"$READERS"
    printf '}\n'
} > "$W/all/p/ask.naab"
in_folder all; F="$OUT"; F_RC=$RC
yours all; before="$(sums "$W/all/u")"
build all; mv "$W/all/p" "$W/all/gone"; in_app all
if [ "$F_RC/$BRC/$RC" = 0/0/0 ] && [ "$OUT" = "$F" ] && has "$OUT" "pear" && has "$OUT" "env.load_dotenv: packed" && ! has "$OUT" YOURS \
   && [ "$(sums "$W/all/u")" = "$before" ]; then
    pass AD-00 "all of them answer as in the project; the files of the same names beside the app are not read and stay as they were"
else fail AD-00 "folder $F_RC, build $BRC, app $RC" "$(diff <(echo "$F") <(echo "$OUT"))
$BERR
$ERR"; fi

# ---- AD-01 --------------------------------------------------------------
project whole; program whole <<'N'
use file
main {
    print("extra: " + file.exists("prompts/extra.md") + " " + file.list_dir("prompts"))
    print("data: " + file.list_dir("data"))
    print("mine: " + file.read("data/mine.csv").trim())
    print("notes: " + file.read("notes/n.md").trim())
    let r = try { file.read("prompts/extra.md") } catch (e) { "not there" }
    print("read: " + r)
}
N
yours whole; build whole; in_app whole
if [ "$BRC/$RC" = 0/0 ] && [ "$OUT" = $'extra: false [a.md, deep, vars]\ndata: [mine.csv, prices.csv]\nmine: YOURS\nnotes: YOURS note\nread: not there' ]; then
    pass AD-01 "a listed folder is the app's whole; beside one listed file the folder is the user's; a folder not listed is the user's"
else fail AD-01 "build $BRC, app $RC" "$OUT
$ERR"; fi

# The app says "data" is there, so what the program writes into it must land.
project into; program into <<'N'
use file
use csv
use io
use path
main {
    print("" + [file.exists("data"), file.is_dir("data"), file.is_file("data"), io.exists("data"), path.exists("data")])
    file.write("made.txt", "made")
    file.write("data/w.txt", "written")
    file.copy("data/prices.csv", "notes.csv")
    print("" + file.list_dir("data") + file.read("data/w.txt"))
}
N
for what in 'csv.write("data/x", [["x"]])' 'file.copy("made.txt", "data/x")' 'file.move("made.txt", "data/x")' 'file.append("data/x", "x")' 'file.create_dir("data/x")'; do
    printf 'use file\nuse csv\nmain { file.write("made.txt", "made") %s print("" + file.list_dir("data")) }\n' "$what" > "$W/into/p/ask2.naab"
    (cd "$W/into/p" && "$NAAB" build ask2.naab -o "$W/into/app2") > /dev/null 2>&1; rm -rf "${W:?}/into/u"; mkdir "$W/into/u"
    OUT="$(cd "$W/into/u" && "$W/into/app2$EXE" 2> /dev/null)"; [ "${OUT//$'\r'/}" = "[prices.csv, x]" ] || into_bad="${into_bad:-}$what: $OUT; "
done
build into; rm -rf "${W:?}/into/u"; mkdir "$W/into/u"; in_app into
if [ "$BRC/$RC" = 0/0 ] && [ "$OUT" = $'[true, true, false, true, true]\n[prices.csv, w.txt]written' ] && [ -z "${into_bad:-}" ] && [ ! -e "$W/into/u/data/prices.csv" ]; then
    pass AD-01w "in an empty folder the folder of a packed file is there; six functions write into it, and the packed file is not put on the disk"
else fail AD-01w "build $BRC, app $RC; ${into_bad:-}" "$OUT
$ERR"; fi

# ---- AD-02 --------------------------------------------------------------
project ways; program ways <<'N'
use file
use path
main {
    let here = path.resolve(".")
    for name in ["data/prices.csv", "./data/prices.csv", "data//prices.csv", "data/../data/prices.csv", here + "/data/prices.csv", "prompts/deep/../a.md"] {
        print(file.read(name).slice(0, 8).trim())
    }
    let other = try { file.read("notes/n.md").trim() } catch (e) { "refused" }
    print("notes: " + other)
}
N
build ways; mkdir -p "$W/ways/elsewhere"; echo ELSEWHERE > "$W/ways/elsewhere/prices.csv"; echo ELSEWHERE > "$W/ways/elsewhere/n.md"
WANT=$'name,pri\nname,pri\nname,pri\nname,pri\nname,pri\nbe brief'
in_app ways; a="$RC|$OUT"
if [ -n "$EXE" ]; then b="3|$WANT"; else
    ln -s ../elsewhere "$W/ways/u/data"; ln -s ../elsewhere "$W/ways/u/notes"; in_app ways; b="$RC|$OUT"
fi
if [ "$BRC" = 0 ] && [ "$a" = "0|$WANT"$'\nnotes: refused' ] && [ "$b" = "3|$WANT" ]; then
    pass AD-02 "six ways to write a name reach the packed file, past a link of that name too; the rules still refuse where the user's link leads"
else fail AD-02 "build $BRC" "plain: $a
linked: $b
$ERR"; fi

# The same past a link at the sandbox level every enforced project starts at,
# which has a list of its own: not /etc.
if [ -z "$EXE" ]; then
    project round; printf 'use file\nmain { print(file.read("me/data/prices.csv").slice(0, 4)) print("" + file.exists("me/prompts/extra.md")) file.write("me/data/prices.csv", "x") }\n' > "$W/round/p/ask.naab"
    yours round; build round; ln -s . "$W/round/u/me"; in_app round
    if [ "$BRC/$RC" = 0/3 ] && [ "$OUT" = $'name\nfalse' ] && has "$ERR" "Rule: app.files" && [ "$(cat "$W/round/u/data/prices.csv")" = "YOURS,YOURS" ]; then
        pass AD-02l "a link back into the folder leads to the packed file too, for reading and for writing"
    else fail AD-02l "build $BRC, app $RC" "$OUT
$ERR"; fi
    project std; sed -i.bak 's/"unrestricted"/"standard"/' "$W/std/p/govern.json"
    printf 'use file\nmain { print(file.read("data/prices.csv").slice(0, 4)) print(file.read("notes/n.md")) }\n' > "$W/std/p/ask.naab"
    build std; ln -s /etc "$W/std/u/data"; ln -s /etc "$W/std/u/notes"; in_app std
    if [ "$BRC" = 0 ] && [ "$RC" != 0 ] && [ "$OUT" = name ]; then pass AD-02s "at sandbox level standard too"
    else fail AD-02s "build $BRC, app $RC" "$OUT
$ERR"; fi
fi

# ---- AD-03 --------------------------------------------------------------
# What is tried<TAB>in one program each, on a listed file or folder
WRITES=$'write\tfile.write("data/prices.csv", "x")
append\tfile.append("prompts/a.md", "x")
write_lines\tfile.write_lines("prompts/deep/b.md", ["x"])
new file\tfile.write("prompts/new.md", "x")
new folder\tfile.create_dir("prompts/more")
delete\tfile.delete("data/prices.csv")
copy over\tfile.copy("out/a.txt", "data/prices.csv")
copy into\tfile.copy("out/a.txt", "prompts")
move over\tfile.move("out/a.txt", "data/prices.csv")
move away\tfile.move("data/prices.csv", "out/p.csv")
move folder\tfile.move("prompts", "out/prompts")
csv.write\tcsv.write("data/prices.csv", [["x"]])
csv.write_dict\tcsv.write_dict("data/prices.csv", [{a: 1}])
io.write_file\tio.write_file("prompts/a.md", "x")
log\tlog.set_output("prompts/a.md")'
try_writes() { # NAME folder|app -- each line of WRITES in its own program; says which was not refused
    local n="$1" how="$2" bad="" what code
    while IFS=$'\t' read -r what code; do
        printf 'use file\nuse csv\nuse io\nuse log\nmain {\n    file.write("out/a.txt", "a")\n    %s\n    print("DONE")\n}\n' "$code" > "$W/$n/p/ask.naab"
        if [ "$how" = folder ]; then in_folder "$n"; else build "$n"; [ "$BRC" = 0 ] || { bad+="$what: not built; "; continue; }; in_app "$n"; fi
        { [ "$RC" = 3 ] && has "$ERR$OUT" "Rule: app.files" && ! has "$OUT" DONE; } || bad+="$what ($RC); "
    done <<<"$WRITES"
    printf '%s' "$bad"
}
project keep; mkdir -p "$W/keep/p/out"; before="$(sums "$W/keep/p/data")$(sums "$W/keep/p/prompts")"
bad="$(try_writes keep folder)"
# A second name for a listed file, one for a file in a listed folder, and a folder that holds a listed file.
if [ -n "$EXE" ]; then more=('file.move("data", "out/data")'); else
    ln "$W/keep/p/data/prices.csv" "$W/keep/p/out/second.csv"; ln "$W/keep/p/prompts/deep/b.md" "$W/keep/p/out/second.md"
    more=('file.write("out/second.csv", "x")' 'file.write("out/second.md", "x")' 'file.move("data", "out/data")')
fi
for code in "${more[@]}"; do
    printf 'use file\nmain { %s\n print("DONE") }\n' "$code" > "$W/keep/p/ask.naab"; in_folder keep
    { [ "$RC" = 3 ] && has "$ERR$OUT" "Rule: app.files"; } || bad+="$code ($RC); "
done
if [ -z "$bad" ] && [ "$(sums "$W/keep/p/data")$(sums "$W/keep/p/prompts")" = "$before" ]; then
    pass AD-03 "in the project $(( $(wc -l <<<"$WRITES") + ${#more[@]} )) ways to change a listed file are refused, and none did"
else fail AD-03 "$bad" "$(sums "$W/keep/p/data")"; fi
yours keep; mkdir -p "$W/keep/u/out"; before="$(sums "$W/keep/u/data")$(sums "$W/keep/u/prompts")"
bad="$(try_writes keep app)"
if [ -z "$bad" ] && [ "$(sums "$W/keep/u/data")$(sums "$W/keep/u/prompts")" = "$before" ]; then
    pass AD-03a "in the app the same are refused, and the user's files of those names stay as they were"
else fail AD-03a "$bad" "$(sums "$W/keep/u/data")"; fi
sed 's#data/prices.csv#out/p1.csv#; s#prompts/a.md#out/a1.md#; s#prompts/deep/b.md#out/b1.md#; s#prompts/new.md#out/new.md#; s#prompts/more#out/more#; s#"prompts"#"out/dir"#; s#"out/prompts"#"out/dir2"#' <<<"$WRITES" > "$W/beside"
bad=""
while IFS=$'\t' read -r what code; do
    rm -rf "${W:?}/keep/p/out"; mkdir -p "$W/keep/p/out/dir"; echo p > "$W/keep/p/out/p1.csv"
    printf 'use file\nuse csv\nuse io\nuse log\nmain {\n    file.write("out/a.txt", "a")\n    %s\n    print("DONE")\n}\n' "$code" > "$W/keep/p/ask.naab"
    in_folder keep; { [ "$RC" = 0 ] && has "$OUT" DONE; } || bad+="$what ($RC); "
done < "$W/beside"
if [ -z "$bad" ]; then pass AD-03c "beside the listed files the same functions work"
else fail AD-03c "$bad" "$ERR"; fi

# ---- AD-04 --------------------------------------------------------------
project py; program py <<'N'
use file
main {
    let text = file.read("data/prices.csv")
    let given = <<python[text]
text.split("\n")[1]
>>
    print("given: " + given)
    let own = try { <<python
open("data/prices.csv").read()[:4]
>> } catch (e) { "cannot open" }
    print("own: " + own)
    let wrote = try { <<python
open("data/prices.csv", "w").write("x")
>> } catch (e) { "cannot write" }
    print("wrote: " + wrote)
}
N
in_folder py; a="$RC|$OUT"; before="$(cksum < "$W/py/p/data/prices.csv")"; yours py; build py; in_app py; b="$RC|$OUT"
if ! python_embedded "$NAAB"; then skip AD-04 "Python is a separate program here"
elif [ "$a" = $'0|given: pear,3\nown: name\nwrote: cannot write' ] && [ "$b" = $'0|given: pear,3\nown: cannot open\nwrote: cannot write' ] \
     && has "$ERR" "it is inside the app" && [ "$(cat "$W/py/u/data/prices.csv")" = "YOURS,YOURS" ] && [ "$(cksum < "$W/py/p/data/prices.csv")" = "$before" ]; then
    pass AD-04 "a Python block works on the text it is given; in the app it cannot open the file, is told why, and does not get the user's"
else fail AD-04 "build $BRC" "folder: $a
app: $b
$ERR"; fi

# A folder that holds one, by a Python rename. With Landlock out of the way, so
# that NAAb's own check answers, as on a Mac and on Windows.
project pymove; mkdir "$W/pymove/p/free"; echo x > "$W/pymove/p/free/x"
moved() { printf 'main { let r = try { <<python\nimport os\nos.rename("%s", "%s2")\n>> } catch (e) { "cannot" } print("" + r) }\n' "$1" "$1" > "$W/pymove/p/ask.naab"
    OUT="$(cd "$W/pymove/p" && timeout 60 "${@:2}" "$NAAB" run ask.naab 2> /dev/null < /dev/null)"; OUT="${OUT//$'\r'/}"; }
ABI="$(ll_abi "$NAAB")"; ABI="${ABI:-0}"   # 0: no Landlock
NOLL=(); [ "$ABI" = 0 ] || NOLL=(python3 "$LL_NOLL")
if ! python_embedded "$NAAB"; then skip AD-04m "Python is a separate program here"
else
    moved data "${NOLL[@]}"; a="$OUT"; moved prompts "${NOLL[@]}"; b="$OUT"; moved free "${NOLL[@]}"; c="$OUT"
    if [ "$a$b" = cannotcannot ] && [ -e "$W/pymove/p/data/prices.csv" ] && [ "$c" = null ] && [ -e "$W/pymove/p/free2/x" ]; then
        pass AD-04m "nor move the folder that holds one; another folder it moves"
    else fail AD-04m "data: $a, prompts: $b, free: $c"; fi
fi

# ---- AD-05 --------------------------------------------------------------
if [ "$ABI" = 0 ]; then skip AD-05 "no Landlock here, which is what holds a shell block (CONTRA-013)"
else
    SHELL_ON=true project sh; program sh <<'N'
use file
main {
    <<sh
echo beside > notes/new.md
(echo changed > data/prices.csv) 2> /dev/null
(echo changed > prompts/a.md) 2> /dev/null
true
>>
    print(file.read("data/prices.csv") + file.read("prompts/a.md") + file.read("notes/new.md"))
}
N
    in_folder sh
    if [ "$OUT" = $'name,price\npear,3\nbe brief\nbeside' ]; then pass AD-05 "a shell block of the project changes neither, and writes beside them"
    else fail AD-05 "exit $RC" "$OUT
$ERR"; fi
fi

# ---- AD-06 --------------------------------------------------------------
judged() { # NAME MORE -- the app's answer to reading a listed file from peek()
    project "$1" "" "$2"; program "$1" <<'N'
use file
fn peek() { return file.read("data/prices.csv") }
main { print("prompt " + file.read("prompts/a.md")) print("got " + peek()) }
N
    build "$1"; in_app "$1"
}
judged free ''; a="$BRC/$RC"; b="$OUT"
project fn "" '"_":0'; python3 -I - "$W/fn/p/govern.json" <<'P'
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8")); j.pop("_")
j["capabilities"]["functions"] = {"level": "hard", "peek": {"allowed_actions": ["FS_WRITE"]}}
json.dump(j, open(sys.argv[1], "w", encoding="utf-8"))
P
cp "$W/free/p/ask.naab" "$W/fn/p/"; build fn; in_app fn; c="$BRC/$RC"; d="$OUT"
if [ "$a" = 0/0 ] && has "$b" "got name,price" && [ "$c" = 0/3 ] && has "$d" "prompt be brief" && ! has "$d" "got"; then
    pass AD-06 "a function whose rules give it no FS_READ does not read the packed file; without that rule it does"
else fail AD-06 "free $a, narrowed $c" "$b
$d
$ERR"; fi

# ---- AD-07 --------------------------------------------------------------
bad=""
KEY="sk-ant-api03-$(printf 'a%.0s' $(seq 48))"
stops() { # WHAT WANT FILES [MORE] -- the project $W/stop/p as it is now, with app.files FILES
    rules "$3" "${4:-}" > "$W/stop/p/govern.json"; rm -f "$W/stop/app$EXE"; build stop
    { [ "$BRC" = 4 ] && has "$BERR" "$2" && [ ! -e "$W/stop/app$EXE" ]; } || bad+="$1 (exit $BRC: $(tail -n 1 <<<"$BERR")); "
    N_STOPS=$((${N_STOPS:-0}+1))
}
# More than one search takes at once.
project large '["data/large.txt"]'; echo 'main { print("runs") }' > "$W/large/p/ask.naab"
python3 -I -c 'import sys; f = open(sys.argv[1], "w"); [f.write("%08d some words and more of them in a line\n" % i) for i in range(500000)]' "$W/large/p/data/large.txt"
build large; [ "$BRC" = 0 ] || bad+="24 MB of text (exit $BRC: $(tail -n 1 <<<"$BERR")); "
{ echo first; printf 'x%.0s' $(seq 70000); echo " api_key = $KEY"; } > "$W/large/p/data/large.txt"; build large
{ [ "$BRC" = 4 ] && has "$BERR" "data/large.txt:2 looks like a key"; } || bad+="a key far into a long line (exit $BRC); "
project stop; echo 'main { print("runs") }' > "$W/stop/p/ask.naab"; P="$W/stop/p"
build stop; in_app stop; control="$BRC/$RC$OUT"
stops "a file that is not there" "no such file" '["data/none.csv"]'
mkdir "$P/empty"; stops "an empty folder" "holds no file" '["empty/"]'
mkdir "$P/dots"; echo x > "$P/dots/.x"; stops "only hidden files" "hidden ones" '["dots"]'
stops "the rules" "belongs to the rules" '["govern.json"]'
echo "key: $KEY" > "$P/data/key.txt"; stops "a key in a file" "data/key.txt:1 looks like a key" '["data/key.txt"]'; rm "$P/data/key.txt"
mkdir -p "$P/keyed/in"; echo "token = $KEY" > "$P/keyed/in/k.md"; stops "a key in a folder" "keyed/in/k.md:1 looks like a key" '["keyed"]'
truncate -s 101M "$P/data/big.bin" 2>/dev/null || head -c 105906176 /dev/zero > "$P/data/big.bin"
stops "too much" "more than 100 MB" '["data/big.bin"]'; rm -f "$P/data/big.bin"
stops "a path the rules block" "do not let the program read" '["data/"]' '"governance":{"agent_id":"a"},"agents":{"a":{"model":"m","blocked_paths":["./data/other.csv"]}}'
stops "NAAb's own record" "writes its record to" '["prompts/"]' '"governance":{"telemetry":"prompts/run.jsonl"}'
rules '["prompts/"]' | sed 's/"mode":"write"/"mode":"none"/' > "$P/govern.json"; build stop
{ [ "$BRC" = 4 ] && has "$BERR" "let the program read none"; } || bad+="files switched off ($BRC); "
if [ -z "$EXE" ]; then
    ln -s prices.csv "$P/data/link.csv"; stops "a link" "is a link" '["data/link.csv"]'
    ln -s data "$P/way"; stops "a link on the way" "way is a link" '["way/prices.csv"]'
    mkdir "$P/linked"; echo x > "$P/linked/x"; ln -s ../data/prices.csv "$P/linked/y"; stops "a link in a folder" "linked/y is a link" '["linked"]'
    mkfifo "$P/data/pipe"; stops "a pipe" "not a file that can be packed" '["data/pipe"]'; rm "$P/data/pipe"
    rm "$P/data/link.csv"
    # A Mac's disk takes no such name.
    if { printf 'x' > "$P/data/$(printf 'b\377d')"; } 2>/dev/null; then stops "a name that is not UTF-8" "cannot hold a file of that name" '["data"]'; rm -f "$P"/data/b*d
    elif [ -z "$MAC" ]; then bad+="no file with a name that is not UTF-8 could be made; "; fi
fi
if [ "$control" = 0/0runs ] && [ -z "$bad" ]; then pass AD-07 "$((N_STOPS+2)) projects that must not become an app stop the build, the reason named; 24 MB of text do not"
else fail AD-07 "control $control; $bad" "$BERR"; fi

# ---- AD-08 --------------------------------------------------------------
bad=""; project entry; echo 'main { print("runs") }' > "$W/entry/p/ask.naab"
while IFS=$'\t' read -r files want; do
    printf '{"mode":"enforce","app":%s}\n' "$files" > "$W/entry/p/govern.json"; in_folder entry
    if [ "$want" = runs ]; then [ "$RC$OUT" = 0runs ] || bad+="$files does not run ($RC); "
    else { [ "$RC" = 4 ] && has "$ERR$OUT" "$want" && ! has "$OUT" runs; } || bad+="$files ($RC); "; fi
done <<'E'
{"files":["data/prices.csv","./prompts/","prompts/../data"]}	leads out
{"files":["data/prices.csv","./prompts/"]}	runs
{"files":[]}	runs
{}	runs
{"files":["../x.csv"]}	leads out
{"files":["/etc/hosts"]}	not relative
{"files":["C:/x.csv"]}	not relative
{"files":["~/x.csv"]}	not relative
{"files":["data\\x.csv"]}	has a
{"files":["https://example.com/x.csv"]}	is an address
{"files":["."]}	whole project
{"files":["./"]}	whole project
{"files":[""]}	names nothing
{"files":"data/prices.csv"}	a list of strings
{"files":["data/prices.csv", 7]}	a list of strings
["data/prices.csv"]	an object
E
if [ -z "$bad" ]; then pass AD-08 "an entry that names nothing below the project refuses the rules (13), and three that do load"
else fail AD-08 "$bad" "$OUT
$ERR"; fi

# ---- AD-09 --------------------------------------------------------------
project dots '["prompts/", "prompts/.named"]'; P="$W/dots/p"
echo x > "$P/prompts/.env"; echo named > "$P/prompts/.named"; mkdir "$P/prompts/.git"; echo x > "$P/prompts/.git/config"
for f in .zz .aa .mm; do echo x > "$P/prompts/$f"; done
printf 'use file\nmain { print("" + file.list_dir("prompts") + file.read("prompts/.named").trim() + file.exists("prompts/.env")) }\n' > "$P/ask.naab"
build dots; in_app dots
if [ "$BRC/$RC" = 0/0 ] && [ "$OUT" = "[.named, a.md, deep, vars]namedfalse" ] && has "$BOUT" "hidden files are left out of a folder: prompts/.aa, prompts/.env, prompts/.git, prompts/.mm, prompts/.zz" \
   && ! has "$(sed -n '/hidden files/p' <<<"$BOUT")" ".named"; then
    pass AD-09 "hidden names stay out and build names them, in one order on every machine; the one that is listed goes in"
else fail AD-09 "build $BRC, app $RC" "$(grep "left out" <<<"$BOUT")
$OUT
$BOUT"; fi

# ---- AD-10 --------------------------------------------------------------
for n in one two; do project "$n"; echo 'main { print("same") }' > "$W/$n/p/ask.naab"; build "$n"; done
touch -d '2001-01-01' "$W/two/p/data/prices.csv" 2>/dev/null; build two
project none '[]'; echo 'main { print("same") }' > "$W/none/p/ask.naab"; build none
form() { python3 -I "$FORGE" "$W/$1/app$EXE" - print page | python3 -I -c 'import json,sys; p=json.load(sys.stdin.buffer); sys.stdout.write("%d%s" % (p["format"], sorted(k for k in p if "data" in k)))'; }
if cmp -s "$W/one/app$EXE" "$W/two/app$EXE" && [ "$(form one)" = "3['data', 'data_folders']" ] && [ "$(form none)" = "2[]" ]; then
    pass AD-10 "the same project gives the same bytes; an app without data files has the format it had"
else fail AD-10 "formats $(form one) and $(form none)" "$(cksum "$W/one/app$EXE" "$W/two/app$EXE")"; fi

# ---- AD-11 --------------------------------------------------------------
"$NAAB" --keygen "$W/key.pem" > /dev/null 2>&1
project seal; printf 'use file\nmain { print(file.read("data/prices.csv")) }\n' > "$W/seal/p/ask.naab"
NAAB_SIGNING_KEY="$(native_path "$W/key.pem")" build seal; cp "$W/seal/app$EXE" "$W/seal/signed$EXE"
python3 -I - "$W/seal/app$EXE" <<'P'
import sys
b = open(sys.argv[1], "rb").read(); i = b.rindex(b"pear,3")
open(sys.argv[1], "wb").write(b[:i] + b"pear,9" + b[i + 6:])
P
in_app seal; a="$RC$OUT"
python3 -I "$FORGE" "$W/seal/signed$EXE" "$W/seal/app$EXE" data data/prices.csv "changed"; in_app seal; b="$RC$OUT"
python3 -I "$FORGE" "$W/seal/signed$EXE" "$W/seal/app$EXE" data-only data/prices.csv $'name,price\npear,9\n'; in_app seal; b+="$RC$OUT"
python3 -I "$FORGE" "$W/seal/signed$EXE" "$W/seal/app$EXE" data data/prices.csv "changed"
NAAB_TRUST_STORE_DIR="$W/author" "$NAAB" --trust-key "$W/key.pem.pub" > /dev/null 2>&1
export NAAB_TRUST_STORE_DIR_KEEP="${NAAB_TRUST_STORE_DIR:-}" NAAB_TRUST_STORE_DIR="$W/author"
in_app seal; c="$RC$OUT"; rm "$W/seal/app$EXE"; cp "$W/seal/signed$EXE" "$W/seal/app$EXE"; in_app seal; d="$RC$OUT"
export NAAB_TRUST_STORE_DIR="$NAAB_TRUST_STORE_DIR_KEEP"
python3 -I "$FORGE" "$W/seal/signed$EXE" "$W/seal/app$EXE" unsign; python3 -I "$FORGE" "$W/seal/app$EXE" "$W/seal/app2$EXE" data data/prices.csv "changed"
mv "$W/seal/app2$EXE" "$W/seal/app$EXE"; in_app seal; e="$RC$OUT"
if [ "$a" = 4 ] && [ "$b" = 44 ] && [ "$c" = 4 ] && [ "$d" = $'0name,price\npear,3' ] && [ "$e" = 0changed ]; then
    pass AD-11 "a changed data file stops the app, signed or not; only one put together again without a signature runs, where no key is trusted"
else fail AD-11 "byte: $a, repaired: $b, trusted: $c, whole: $d, unsigned: $e" "$ERR"; fi

# ---- AD-12 --------------------------------------------------------------
project bytes '["data/raw.bin", "prompts/"]'
python3 -I -c 'import sys; open(sys.argv[1], "wb").write(bytes(range(256)) * 3 + b"a\r\nb\n\x00")' "$W/bytes/p/data/raw.bin"
printf 'use file\nmain { file.copy("data/raw.bin", "copy.bin") print("" + file.size("data/raw.bin")) }\n' > "$W/bytes/p/ask.naab"
build bytes; in_app bytes; SHOWN="$("$NAAB" inspect "$W/bytes/app$EXE")"; SHOWN="${SHOWN//$'\r'/}"
"$NAAB" inspect "$W/bytes/app$EXE" --show data/raw.bin > "$W/bytes/shown.bin"
if [ "$RC$OUT" = 0774 ] && cmp -s "$W/bytes/shown.bin" "$W/bytes/p/data/raw.bin" && cmp -s "$W/bytes/u/copy.bin" "$W/bytes/p/data/raw.bin" \
   && has "$SHOWN" "774 B       data/raw.bin" && has "$SHOWN" "8 B         prompts/deep/b.md" && ! has "$SHOWN" "modules"; then
    pass AD-12 "inspect names every file with its size; --show and file.copy give its bytes"
else fail AD-12 "app $RC $OUT" "$SHOWN"; fi

project many '["prompts/"]'; for i in $(seq 100 130); do echo "$i" > "$W/many/p/prompts/$i.md"; done
echo 'main { print("many") }' > "$W/many/p/ask.naab"; build many; SHOWN="$("$NAAB" inspect "$W/many/app$EXE")"
if [ "$BRC" = 0 ] && has "$BOUT" "in 34 files. naab-lang inspect names them all" && [ "$(grep -c 'prompts/1[0-3][0-9].md' <<<"$BOUT")" = 20 ] \
   && [ "$(grep -c 'prompts/1[0-3][0-9].md' <<<"$SHOWN")" = 31 ] && ! has "$SHOWN" "names them all"; then
    pass AD-12m "of many files build names 20 and says how many there are; inspect names each"
else fail AD-12m "build $BRC" "$BOUT"; fi

# ---- AD-13 --------------------------------------------------------------
project child '[]'; mkdir "$W/child/p/shared"
printf '{"app":{"files":["data/prices.csv"]}}\n' > "$W/child/p/shared/base.json"
sed -i.bak 's#^{#{"extends":"./shared/base.json",#' "$W/child/p/govern.json"
printf 'use file\nmain { file.write("notes/n.md", "x") print("beside") file.write("data/prices.csv", "x") print("DONE") }\n' > "$W/child/p/ask.naab"
in_folder child; a="$RC$OUT"; r="$ERR"; echo 'main { }' > "$W/child/p/ask.naab"; build child
if has "$a" "3beside" && ! has "$a" DONE && has "$r$a" "Rule: app.files" && [ "$BRC" = 4 ] && has "$BERR" "base.json" && has "$BERR" "own govern.json"; then
    pass AD-13 "a file the rules extend makes its files read only here, and packs nothing: build says where to list them"
else fail AD-13 "run $a, build $BRC" "$BERR"; fi

# ---- AD-14 --------------------------------------------------------------
project code '["notes/"]'; printf 'use process\nmain { process.run("curl", []) }\n<<python\n1\n>>\n' > "$W/code/p/notes/sample.naab"
printf 'use file\nmain { print("" + file.size("notes/sample.naab")) }\n' > "$W/code/p/ask.naab"; build code; in_app code
SHOWN="$("$NAAB" inspect "$W/code/app$EXE")"
if [ "$BRC/$RC" = 0/0 ] && has "$SHOWN" "notes/sample.naab" && ! has "$SHOWN" "modules" && ! has "$SHOWN" "curl" && ! has "$SHOWN" "installed"; then
    pass AD-14 "a data file with NAAb code in it is data: no module, and nothing the app needs or starts"
else fail AD-14 "build $BRC, app $RC" "$SHOWN"; fi

# ---- AD-15 --------------------------------------------------------------
if [ -n "$EXE$MAC" ]; then
    back='data\\\\prices.csv'; [ -n "$EXE" ] || back='data/PRICES.csv'
    project case; printf 'use file\nmain {\n print(file.read("DATA/Prices.CSV").slice(0, 4) + file.read("%b").slice(0, 4) + file.list_dir("PROMPTS"))\n file.write("Data/PRICES.csv", "x")\n print("DONE") }\n' "$back" > "$W/case/p/ask.naab"
    yours case; build case; in_app case
    if [ "$BRC/$RC" = 0/3 ] && [ "$OUT" = "namename[a.md, deep, vars]" ] && [ "$(cat "$W/case/u/data/prices.csv")" = "YOURS,YOURS" ]; then
        pass AD-15 "other letters and \\ name the packed file, for reading and for writing"
    else fail AD-15 "build $BRC, app $RC" "$OUT
$ERR"; fi
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]; exit

# ============================================================
# Kill table: each part of the engine replaced or taken out, rebuilt, this suite run.
# Two were caught only after an arm was added for them (AD-02l, the first line of
# AD-01w), three after an arm was sharpened (AD-02s, AD-07, AD-11).
#   readers do not ask for a packed file                               AD-00 AD-01 AD-02 AD-02l AD-02s AD-04 AD-06 AD-09 AD-11
#   a name is found only by where it leads on the disk                 AD-02 AD-02s
#   ... only by its text                                               AD-02l
#   a listed folder does not say what is not in it                     AD-01 AD-02l AD-03a
#   a listing shows the disk's names only                              AD-01w
#   the folder of a packed file is there only when the disk has it     AD-01w
#   ... and is not made for a file written into it                     AD-01w
#   the app's files may be written                                     AD-02l AD-03a AD-04
#   the project's may                                                  AD-03 AD-03a AD-04 AD-04m AD-05 AD-13
#   a hard link to a listed file is written                            AD-03
#   ... to one in a listed folder                                      AD-03
#   the folder that holds one is moved                                 AD-03 AD-03a AD-04m
#   ... by a Python block                                              AD-04m
#   copying a listed file out counts as writing it                     AD-01w AD-12
#   the rules judge where a link leads, not the name                   AD-02 AD-02s
#   the sandbox does                                                   AD-02s
#   a Python block opens the user's file                               AD-04
#   Landlock is not told                                               AD-05
#   data files are not searched for keys                               AD-07
#   the search skips every other piece                                 AD-07
#   the search takes a file in one piece                               AD-07
#   links are followed into the app                                    AD-07
#   a rules file is packed as data                                     AD-07
#   the rules are not asked for each file                              AD-07
#   ... nor for the filesystem as a whole                              AD-07
#   no limit on the size                                               AD-07
#   NAAb's record may lie in a listed folder                           AD-07
#   an empty folder is accepted                                        AD-07
#   hidden files go in                                                 AD-07 AD-09
#   ... stay out unsaid                                                AD-09
#   a file the rules extend says what is packed                        AD-13
#   ... and does not make it read only                                 AD-13
#   any text is an entry                                               AD-08
#   any type is a list                                                 AD-08
#   every app is of the new format                                     AD-10
#   a data file's checksum is not compared                             AD-11
#   --show does not find data files                                    AD-12
#   build names every file                                             AD-12m
# ============================================================
