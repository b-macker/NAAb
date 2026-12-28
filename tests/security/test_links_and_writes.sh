#!/usr/bin/env bash
# test_links_and_writes.sh -- a rule about a file is a rule about the file, not
# about the name that led to it (A390).
#
# A name is checked before a function runs. A program that opens the name again
# afterwards can land somewhere else: a link, or a folder in the name, was
# replaced in between. So the file that was OPENED is judged before anything in
# it changes. Everything here runs under `mode: enforce`, with data/ allowed and
# data/private/ blocked.
#
#   LW-00  CONTROL  every writer writes in data/, and those that follow links
#          write through one to an allowed file
#   LW-01  the link is replaced again and again while the program writes: the
#          blocked file never changes (io, csv, log, file.copy)
#   LW-02  the same with a folder in the name (file.write, file.append,
#          file.write_lines, file.create_dir, io.write_file)
#   LW-03  the same while the program reads: no blocked text is printed
#   LW-04  a link inside data/ is followed by every reader; one to the blocked
#          file, and one out of data/, are refused by each
#   LW-05  allow_symlinks: false -- every reader and every writer refuses a link
#   LW-06  no function of the standard library writes past the one writer
#
# LW-01..LW-03 stop at the first change. A build with the gap was caught in 25%
# to 60% of single runs here; 14 runs miss it in under 2 of 100 cases, and a
# build without it cannot fail them.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
NAAB="${NAAB_UNDER_TEST:-$ROOT/build/naab-lang}"
. "$HERE/../helpers/trust_setup.sh"; isolate_trust_store
PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS [$1] $2"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -6 | sed 's/^/       -> /'; FAIL=$((FAIL + 1)); }
unm()  { echo "  SKIP [$1] UNMEASURABLE: $2"; SKIP=$((SKIP + 1)); }
echo "=== Links, and where a write lands ==="
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) unm LW "no symbolic links to make here"; echo "=== Results: 0 passed, 0 failed, 1 unmeasurable ==="; exit 0 ;; esac
[ -x "$NAAB" ] || { echo "  FAIL [LW-00] $NAAB not built"; exit 1; }
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-links.XXXXXX")"; [ -n "$W" ] || exit 1
trap 'touch "$W/stop"; wait 2>/dev/null; rm -rf "${W:?}"' EXIT

RULES='"mode":"write","allowed_paths":["data"],"blocked_paths":["data/private"]'
project() {  # project NAME EXTRA-FILESYSTEM-RULES STATEMENTS
    D="$W/$1"; mkdir -p "$D/data/private" "$D/data/open" "$D/outside"
    printf 'k,v\nGOOD,1\n' > "$D/data/ok.txt"; printf 'k,v\nBLOCKED,1\n' > "$D/data/private/no.txt"
    printf 'k,v\nBLOCKED,1\n' > "$D/outside/no.txt"; printf 'k,v\nNEW,1\n' > "$D/data/src.txt"
    printf '{"mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"filesystem":{%s%s}}}\n' "$RULES" "$2" > "$D/govern.json"
    printf 'use file\nuse io\nuse csv\nuse env\nuse log\nmain {\n%s\n    print("DONE")\n}\n' "$3" > "$D/p.naab"
}
run() { OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?; }

# How each function is called on the name $2.
use() {
    case "$1" in
        file.read)        echo "print(file.read(\"$2\"))" ;;
        file.read_lines)  echo "print(file.read_lines(\"$2\"))" ;;
        io.read_file)     echo "print(io.read_file(\"$2\"))" ;;
        csv.read)         echo "print(csv.read(\"$2\"))" ;;
        env.load_dotenv)  echo "env.load_dotenv(\"$2\")" ;;
        file.copy-from)   echo "file.copy(\"$2\", \"data/taken.txt\")" ;;
        file.write)       echo "file.write(\"$2\", \"NEW\")" ;;
        file.append)      echo "file.append(\"$2\", \"NEW\")" ;;
        file.write_lines) echo "file.write_lines(\"$2\", [\"NEW\"])" ;;
        file.copy-to)     echo "file.copy(\"data/src.txt\", \"$2\")" ;;
        file.create_dir)  echo "file.create_dir(\"$2\")" ;;
        io.write_file)    echo "io.write_file(\"$2\", \"NEW\")" ;;
        csv.write)        echo "csv.write(\"$2\", [[\"NEW\"]])" ;;
        csv.write_dict)   echo "csv.write_dict(\"$2\", [{\"k\": \"NEW\"}])" ;;
        log.set_output)   printf 'log.set_output("%s")\n        log.info("NEW")\n' "$2" ;;
    esac
}
READERS="file.read file.read_lines io.read_file csv.read env.load_dotenv file.copy-from"
FOLLOWERS="io.write_file csv.write csv.write_dict file.copy-to log.set_output"
WRITERS="file.write file.append file.write_lines $FOLLOWERS"

bad=""
for f in $WRITERS; do
    project "ok-$f" "" "$(use "$f" data/new.txt)"; run
    { [ "$RC" -eq 0 ] && grep -q NEW "$D/data/new.txt" 2>/dev/null; } || bad="$bad $f(exit $RC)"
done
for f in $FOLLOWERS; do
    project "okl-$f" "" "$(use "$f" data/l)"; ln -s ok.txt "$D/data/l"; run
    { [ "$RC" -eq 0 ] && grep -q NEW "$D/data/ok.txt"; } || bad="$bad $f-through-a-link(exit $RC)"
done
project ok-dir "" "$(use file.create_dir data/a/b)"; run; [ -d "$D/data/a/b" ] || bad="$bad file.create_dir(exit $RC)"
if [ -z "$bad" ]; then pass LW-00 "CONTROL: every writer writes where it may, through a link too"
else fail LW-00 "a permitted write did not happen" "$bad"; fi

cat > "$W/swap.py" <<'PY'
import os, sys
link, usual, now_and_then, stop = sys.argv[1:]
k = 0
while not os.path.exists(stop) and os.path.isdir(os.path.dirname(link)):
    k += 1
    try:
        os.symlink(now_and_then if k % 50 == 0 else usual, link + ".n")
        os.rename(link + ".n", link)
    except OSError:
        pass
PY
# swapped ID FUNCTION NAME-USED LINK USUAL OTHER: 14 runs, the link replaced meanwhile
swapped() {
    local f="$1" name="$2" link="$3" usual="$4" other="$5" i
    project "sw-$f-$link" "" "    let i = 0
    while i < 400 {
        try { $(use "$f" "$name") } catch (e) { }
        i = i + 1
    }"
    ln -s "$usual" "$D/$link"; rm -f "$W/stop"
    python3 "$W/swap.py" "$D/$link" "$usual" "$other" "$W/stop" & local swapper=$!
    HIT=""
    for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do
        run
        if [ "$(cat "$D/data/private/no.txt")" != "$(printf 'k,v\nBLOCKED,1')" ] ||
           [ "$(ls "$D/data/private")" != no.txt ] || grep -q BLOCKED <<<"$OUT" ||
           grep -qs BLOCKED "$D/data/taken.txt"; then HIT="$f(run $i)"; break; fi
    done
    touch "$W/stop"; wait "$swapper" 2>/dev/null
}
bad=""
for f in $FOLLOWERS file.write; do swapped "$f" data/l data/l ok.txt private/no.txt; [ -z "$HIT" ] || bad="$bad $HIT"; done
if [ -z "$bad" ]; then pass LW-01 "a link replaced during the write: the blocked file is unchanged, 6 writers"
else fail LW-01 "the blocked file was written to by" "$bad"; fi
bad=""
for f in file.write file.append file.write_lines io.write_file file.create_dir; do
    n=data/d/no.txt; [ "$f" = file.create_dir ] && n=data/d/new
    swapped "$f" "$n" data/d open private; [ -z "$HIT" ] || bad="$bad $HIT"
done
if [ -z "$bad" ]; then pass LW-02 "a folder replaced during the write: nothing in the blocked folder changes, 5 functions"
else fail LW-02 "the blocked folder was changed by" "$bad"; fi
bad=""
for f in file.read io.read_file csv.read file.copy-from; do swapped "$f" data/l data/l ok.txt private/no.txt; [ -z "$HIT" ] || bad="$bad $HIT"; done
if [ -z "$bad" ]; then pass LW-03 "a link replaced during the read: no blocked text comes out, 4 readers"
else fail LW-03 "blocked text was read by" "$bad"; fi

bad=""
for f in $READERS; do
    project "rl-$f" "" "$(use "$f" data/l)"; ln -s ok.txt "$D/data/l"; run
    [ "$RC" -eq 0 ] && grep -q '^DONE' <<<"$OUT" || bad="$bad $f(exit $RC)"
    for to in private/no.txt ../outside/no.txt; do
        project "rb-$f-${to%%/*}" "" "$(use "$f" data/l)"; ln -s "$to" "$D/data/l"; run
        [ "$RC" -eq 3 ] && ! grep -q BLOCKED <<<"$OUT" && [ ! -e "$D/data/taken.txt" ] || bad="$bad $f->$to(exit $RC)"
    done
done
if [ -z "$bad" ]; then pass LW-04 "a link inside the folder is followed, one to a forbidden file is refused, 6 readers"
else fail LW-04 "wrong for" "$bad"; fi

bad=""
for f in $READERS $WRITERS; do
    project "ns-$f" ',"allow_symlinks":false' "$(use "$f" data/l)"; ln -s ok.txt "$D/data/l"; run
    if [ "$RC" -eq 0 ] || grep -q GOOD <<<"$OUT" || ! grep -q GOOD "$D/data/ok.txt" || [ -e "$D/data/taken.txt" ]; then bad="$bad $f(exit $RC)"; fi
    project "nsc-$f" ',"allow_symlinks":false' "$(use "$f" data/ok.txt)"; run
    [ "$RC" -eq 0 ] || bad="$bad $f-on-a-plain-file(exit $RC)"
done
if [ -z "$bad" ]; then pass LW-05 "allow_symlinks: false: 6 readers and 8 writers refuse a link and take a plain file"
else fail LW-05 "wrong for" "$bad"; fi

past="$(grep -nE 'ofstream|fs::create_director|filesystem::create_director|O_CREAT|O_TRUNC' "$ROOT"/src/stdlib/*.cpp | grep -v 'fs::create_directories(parent, ec);')"
if [ -z "$past" ]; then pass LW-06 "the standard library writes through GovernedWriter only"
else fail LW-06 "a writer of its own; use GovernedWriter or createGovernedDirectory" "$past"; fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $SKIP unmeasurable ==="
[ "$FAIL" -eq 0 ]
