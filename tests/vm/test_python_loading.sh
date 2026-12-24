#!/usr/bin/env bash
# A364: NAAb loads the machine's own Python when it starts, instead of naming
# one exact libpythonX.Y as a library it cannot start without. Where there is
# none to load, a <<python>> block runs through python3 -- and gives the same
# value.
#
# What the v2.0.1 to v2.0.3 downloads did (observed 2026-12-24): the Linux
# tarball did not start on a machine without Python 3.14's shared library,
# whether or not the program had a Python block; and in every tarball a block
# ending in an expression gave null.
#
#   PL-00  CONTROL: naab-lang runs a program here and prints its result
#   PL-01  neither naab-lang nor naab-gov needs a Python library to start
#   PL-02  `naab-lang version` says where Python blocks run; inside NAAb, it is
#          the version `python3` names
#   PL-03  through python3, every value in the table is the expected one
#   PL-04  inside NAAb, the same program prints the same lines
#   PL-05  through python3 on the tree-walker, the same lines
#   PL-06  through python3, what a block printed is shown once: beside its
#          value, and where the program does not use the value; a text that IS
#          the value and is used is not shown as well (both engines)
#   PL-07  through python3, a failing block raises, naming the error and not
#          NAAb's own frame, and keeps what it printed
#   PL-08  a python3 whose shared library is another version's, or no library
#          at all, is not loaded: the block still runs, through python3
#   PL-08r a python3 in a relative or empty PATH entry is a file the project may
#          write: nothing is loaded into NAAb, and the block runs through it
#   PL-09  a project that disables shell refuses a separate Python and says
#          why Python is separate here; PL-09c CONTROL: the same project runs
#          the block when Python is inside NAAb
#   PL-10  naab-lang and naab-gov agree on which it is: the engine-limit notice
#          about separate programs appears for python3, not for Python inside
#          NAAb (PL-10c), from both binaries
#   PL-11  the parse follows the Python that was loaded, not one version
#   PL-14  through python3, printed text is UTF-8 whatever the system's encoding
#   PL-15  through python3, async functions that print at once lose no line
#   PL-13  a dict with many keys is shown in the same order on both routes
#   PL-12  with no python3 a program without a Python block runs, and a Python
#          block raises an error that names python3
#
# "Through python3" is forced by a python3 on PATH that does not say its
# version, as a pyenv shim does not: NAAb then loads no library.
#
# Red on 78bf58cf (observed): PL-01, PL-02, and with a build without pybind11
# PL-03, PL-05 and PL-07.
# Kill table (each planted alone, rebuilt, run; observed 2026-12-24):
#   nothing is ever loaded                               PL-02
#   the library's version is not checked                 PL-08
#   a missing symbol is not checked                      PL-08
#   a relative PATH entry is accepted                    PL-08r
#   blocks are parsed as Python 3.10, whatever is loaded PL-11
#   the runner sends no value                            PL-03 PL-05 PL-06 PL-07
#                                                        PL-08 PL-13
#   the runner's own frame is shown in an error          PL-07
#   a python3 that fails is not an error                 PL-07 PL-12
#   a dict arrives with its keys sorted                  PL-13
#   printed text is buffered as well as being the value  PL-06
#   the VM, or the tree-walker, shows it where it is used; the VM never shows it
#                                                        PL-06 (each)
#   the shell-off refusal without its reason             PL-09
#   stdout is left in the system's encoding              PL-14
#   the text is kept in one buffer for every thread; it is not cleared
#                                                        PythonThroughPython3
#                                                        in the unit tests
#                                                        (PL-15 passes: it can
#                                                        show the first only by
#                                                        chance)
#   the contradiction check takes Python as in-process   PL-10
# PL-01 has no mutant: it is red on every build that links libpython, as
# 78bf58cf's does.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { case "$1" in /*|[A-Za-z]:*) echo "$1" ;; *) echo "$PWD/$1" ;; esac; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"
GOV="$(abs "${2:-$ROOT/build/naab-gov}")"
source "$ROOT/tests/helpers/trust_setup.sh"
source "$ROOT/tests/helpers/python_embedded.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -20 | sed 's/^/       /'; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
finish() { echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; [ "$FAIL" -eq 0 ]; exit; }

W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
[ -x "$NAAB" ] || { fail PL-00 "naab-lang not built"; finish; }

# run DIR FILE [PATH-DIR] [ARG...] -> OUT (stdout), ERR, RC
run() {
    local d="$1" f="$2" p="${3:-}"; shift 3 2>/dev/null || shift $#
    OUT="$(cd "$d" && PATH="${p:+$p:}$PATH" timeout 60 "$NAAB" run "$@" "$f" 2>"$W/err")"; RC=$?
    OUT="${OUT//$'\r'/}"; ERR="$(tr -d '\r' < "$W/err")"
}

# ---- PL-00
mkdir -p "$W/a"; printf '{"version":"4.0","mode":"audit"}\n' > "$W/a/govern.json"
printf 'main {\n    print("PL00_" + string(6 * 7))\n}\n' > "$W/a/hello.naab"
run "$W/a" hello.naab
if [ "$RC" = 0 ] && grep -qx PL00_42 <<<"$OUT"; then pass PL-00 "CONTROL: a program runs and prints its result"
else fail PL-00 "a trivial program does not run (rc=$RC)" "$OUT$ERR"; finish; fi

# ---- PL-01
needed() { # the libraries a binary names, one per line
    if command -v readelf >/dev/null 2>&1 && readelf -h "$1" >/dev/null 2>&1; then readelf -d "$1" | grep NEEDED
    elif command -v otool >/dev/null 2>&1; then otool -L "$1" | tail -n +2
    elif command -v objdump >/dev/null 2>&1; then objdump -p "$1" | grep 'DLL Name'
    fi
}
for b in "$NAAB" "$GOV"; do
    n="$(basename "$b")"
    [ -x "$b" ] || { unm "PL-01/$n" "$n is not built"; continue; }
    libs="$(needed "$b")"
    if [ -z "$libs" ]; then unm "PL-01/$n" "no tool here lists a binary's libraries"
    elif grep -qi python <<<"$libs"; then fail "PL-01/$n" "$n cannot start without a Python library" "$(grep -i python <<<"$libs")"
    else pass "PL-01/$n" "$n names $(wc -l <<<"$libs" | tr -d ' ') libraries, none of them Python"; fi
done

# ---- PL-02
WHERE="$(grep '^Python blocks: ' <<<"$("$NAAB" version 2>/dev/null | tr -d '\r')")"
P3="$(python3 -c 'import sys; sys.stdout.write("Python " + sys.version.split()[0])' 2>/dev/null)" || P3=""
EMBEDDED=0; python_embedded "$NAAB" && EMBEDDED=1
if [ "$EMBEDDED" = 1 ] && grep -qF "($P3, " <<<"$WHERE"; then pass PL-02 "$WHERE"
elif [ "$EMBEDDED" = 0 ] && grep -qE '^Python blocks: through python3 \(.+\)$' <<<"$WHERE"; then pass PL-02 "$WHERE"
else fail PL-02 "version does not say where Python blocks run, or names another Python than python3 (${P3:-none})" "$WHERE"; fi

# ---- the two routes
[ -n "$P3" ] || { for a in PL-03 PL-04 PL-05 PL-06 PL-07 PL-08 PL-09 PL-09c PL-10 PL-10c PL-11 PL-12; do unm $a "no python3 here"; done; finish; }
REAL="$(command -v python3)"
mkdir -p "$W/shim"; SHIM="$W/shim"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) SHIM="" ;;   # Windows never loads one: PATH as it is
    *) printf '#!/bin/sh\nexec "%s" "$@"\n' "$REAL" > "$W/shim/python3"; chmod +x "$W/shim/python3" ;;
esac

# One program, one line per case: NAME=value type. Each block ends in the case.
cat > "$W/a/cases.py" <<'PY'
import sys
cases = [
    ("int", "x = 20\nx * 2 + 2"),
    ("float", "1.5"),
    ("whole_float", "5.0"),
    ("bool", "3 > 2"),
    ("none", "None"),
    ("string", "'a' + 'b'"),
    ("digits_text", "'007'"),
    ("true_text", "'True'"),
    ("empty_text", "''"),
    ("lines_text", "'a\\nb\\n'"),
    ("unicode", "'\\u00e9\\u2713'"),
    ("list", "[1, 2.5, None, True, 'x']"),
    ("tuple", "(1, (2, 3))"),
    ("dict", "{'k': {'d': [1]}}"),
    ("dict_like_marker", "{'d': 1}"),
    ("big", "2 ** 40"),
    ("bigger", "10 ** 30"),
    ("negative", "-(2 ** 31)"),
    ("infinite", "[float('inf'), float('-inf')]"),
    ("multi_line", "sum([\n    1,\n    2,\n])"),
    ("statement", "y = 5"),
    ("printed", "print('hello')"),
    ("printed_number", "print(5)"),
    ("printed_lines", "print('a')\nprint('b')"),
    ("printed_and_value", "print('log')\n7"),
    ("comment_last", "9\n# a comment"),
    ("object", "import datetime\ndatetime.date(2020, 1, 2)"),
    ("import_future", "from __future__ import annotations\nlen('abc')"),
    ("own_name", "__name__"),
]
out = ["main {"]
for name, code in cases:
    out.append("    let v_%s = <<python\n%s\n>>" % (name, code))
    shown = "string" if name == "object" else "json.stringify"
    out.append("    print(\"%s=\" + %s(v_%s) + \" \" + typeof(v_%s))" % (name, shown, name, name))
out.append("}")
sys.stdout.buffer.write(("use json\n" + "\n".join(out) + "\n").encode("utf-8"))
PY
python3 "$W/a/cases.py" > "$W/a/cases.naab"
cat > "$W/expected" <<'EOF2'
int=42 int
float=1.5 float
whole_float=5.0 float
bool=true bool
none=null null
string="ab" string
digits_text="007" string
true_text="True" string
empty_text="" string
lines_text="a\nb\n" string
unicode="é✓" string
list=[1,2.5,null,true,"x"] array
tuple=[1,[2,3]] array
dict={"k":{"d":[1]}} dict
dict_like_marker={"d":1} dict
big=1099511627776.0 float
bigger=1e+30 float
negative=-2147483648 int
infinite=[null,null] array
multi_line=3 int
statement=null null
printed="hello" string
printed_number="5" string
printed_lines="a\nb" string
printed_and_value=7 int
comment_last=9 int
own_name="__main__" string
import_future=3 int
object=2020-01-02 python_object
EOF2
sort "$W/expected" > "$W/expected.sorted"
table() { # ID TEXT: the case lines OUT holds are exactly the expected ones
    local got; got="$(grep -E '^[a-z_]+=.* [a-z_]+$' <<<"$OUT" | sort)"
    if [ "$RC" = 0 ] && [ "$got" = "$(cat "$W/expected.sorted")" ]; then pass "$1" "$2"
    else fail "$1" "$2: not so (rc=$RC)" "$(diff "$W/expected.sorted" - <<<"$got"; tail -3 <<<"$ERR")"; fi
}
run "$W/a" cases.naab "$SHIM"
table PL-03 "through python3 all $(wc -l < "$W/expected" | tr -d " ") values are the expected ones"
VIA_PY3="$OUT"
if [ "$EMBEDDED" = 1 ]; then
    run "$W/a" cases.naab ""
    table PL-04 "inside NAAb the same program prints the same values"
else unm PL-04 "Python is not inside NAAb here: $WHERE"; fi
run "$W/a" cases.naab "$SHIM" --tree-walk
table PL-05 "through python3 on the tree-walker, the same values"

# ---- PL-06
cat > "$W/a/shown.naab" <<'EOF2'
main {
    let used = <<python
print("TEXT")
>>
    print("used=" + string(used))
    <<python
print("STATEMENT")
>>
    let both = <<python
print("BESIDE")
7
>>
    print("both=" + string(both))
    let parsed = <<python -> JSON
print("[1, 2]")
>>
    print("parsed=" + string(parsed))
}
EOF2
printf '%s\n' used=TEXT STATEMENT BESIDE both=7 "parsed=[1, 2]" > "$W/shown"
bad=""
for engine in "" --tree-walk; do
    run "$W/a" shown.naab "$SHIM" $engine
    [ "$RC" = 0 ] && [ "$(tr -d '\r' <<<"$OUT")" = "$(cat "$W/shown")" ] || bad="$bad
${engine:-default engine}: $OUT"
done
if [ -z "$bad" ]; then pass PL-06 "through python3, what a block printed is shown once"
else fail PL-06 "a python3 block's output is lost or doubled" "$bad"; fi

# ---- PL-14
cat > "$W/a/enc.naab" <<'EOF2'
main {
    let r = <<python
print("caf\u00e9 \u2713")
print("two")
>>
    print("R=" + r)
}
EOF2
OUT="$(cd "$W/a" && PYTHONIOENCODING=ascii PATH="${SHIM:+$SHIM:}$PATH" "$NAAB" run enc.naab 2>/dev/null | tr -d '\r')"
if [ "$OUT" = "$(printf 'R=caf\303\251 \342\234\223\ntwo')" ]; then pass PL-14 "printed text is UTF-8 whatever the system's encoding"
else fail PL-14 "printed text depends on the system's encoding" "$OUT"; fi

# ---- PL-15
cat > "$W/a/many.naab" <<'EOF2'
async fn say(n) {
    <<python[n]
print("LINE" + str(n))
>>
    return n
}
main {
    let running = []
    for i in 0..16 { running.push(say(i)) }
    for f in running { await f }
}
EOF2
run "$W/a" many.naab "$SHIM"
GOT="$(tr -d '\r' <<<"$OUT" | grep -oE 'LINE[0-9]+' | sort -u | wc -l | tr -d ' ')"
if [ "$RC" = 0 ] && [ "$GOT" = 16 ]; then pass PL-15 "16 async functions that print at once lose no line"
else fail PL-15 "$GOT of 16 lines arrived (rc=$RC)" "$OUT$ERR"; fi

# ---- PL-13
cat > "$W/a/order.naab" <<'EOF2'
main {
    print(<<python
{k: i for i, k in enumerate("tea cup zebra apple mango kiwi pear fig plum lime date nut".split())}
>>
)
}
EOF2
run "$W/a" order.naab "$SHIM"; A="$OUT"
run "$W/a" order.naab ""; B="$OUT"
if [ "$EMBEDDED" != 1 ]; then unm PL-13 "Python is not inside NAAb here"
elif grep -q zebra <<<"$A" && [ "$A" = "$B" ]; then pass PL-13 "a dict is shown in the same order on both routes"
else fail PL-13 "a dict's order depends on where Python runs" "python3: $A
inside:  $B"; fi

# ---- PL-07
cat > "$W/a/fail.naab" <<'EOF2'
fn attempt(name, f) {
    try {
        let v = f()
        print(name + " NO ERROR " + string(v))
    } catch (e) {
        print(name + " CAUGHT " + string(e))
    }
}
main {
    attempt("raise", fn() { return <<python
print("before")
raise ValueError("boom")
>>
 })
    attempt("syntax", fn() { return <<python
def f(:
>>
 })
    attempt("exit", fn() { return <<python
import sys
sys.exit(3)
>>
 })
    attempt("keys", fn() { return <<python
{1: 2}
>>
 })
    attempt("cycle", fn() { return <<python
a = []
a.append(a)
a
>>
 })
}
EOF2
run "$W/a" fail.naab "$SHIM"
bad=""
for want in 'raise CAUGHT' 'ValueError: boom' 'syntax CAUGHT' 'SyntaxError' 'exit CAUGHT' 'exit code 3' \
            'keys CAUGHT' 'Dictionary keys must be strings' 'cycle CAUGHT' 'maximum depth (64)'; do
    grep -qF "$want" <<<"$OUT" || bad="$bad [missing: $want]"
done
grep -q 'NO ERROR' <<<"$OUT" && bad="$bad [a failing block raised nothing]"
grep -q '_naab_run\|naab_block_runner' <<<"$OUT" && bad="$bad [NAAb's own frame is shown]"
grep -qx before <<<"$OUT" || bad="$bad [the output before the failure is lost]"
if [ "$RC" = 0 ] && [ -z "$bad" ]; then pass PL-07 "through python3 a failing block raises with Python's own message"
else fail PL-07 "a failure through python3 is reported wrongly (rc=$RC):$bad" "$OUT"; fi

# ---- PL-08
if [ -z "$SHIM" ]; then unm PL-08 "NAAb loads no library on Windows"
else
    bad=""
    wrong() { # NAME LIBRARY-FILE: a python3.99 with that file as its library
        local d="$W/$1"; mkdir -p "$d/bin" "$d/lib"
        cp "$W/shim/python3" "$d/bin/python3.99"; ln -s python3.99 "$d/bin/python3"
        cp "$2" "$d/lib/libpython3.99.so.1.0"; cp "$2" "$d/lib/libpython3.99.dylib"
        printf 'main {\n    print("V=" + string(<<python\n40 + 2\n>>\n))\n}\n' > "$W/a/v.naab"
        run "$W/a" v.naab "$d/bin"
        local where; where="$(PATH="$d/bin:$PATH" "$NAAB" version | grep '^Python blocks')"
        grep -qx 'V=42' <<<"$OUT" || bad="$bad [$1: no value: $OUT$ERR]"
        grep -q "through python3 (.*$3" <<<"$where" || bad="$bad [$1: $where]"
    }
    printf 'not a library\n' > "$W/notes.txt"
    wrong junk "$W/notes.txt" ""
    LIB="$(sed -n 's/^Python blocks: inside NAAb (Python [^,]*, \(.*\))$/\1/p' <<<"$WHERE")"
    if [ -n "$LIB" ] && [ -f "$LIB" ]; then wrong other "$LIB" "not 3.99"; fi
    FFI="$(ldd "$NAAB" 2>/dev/null | awk '/libffi/ { print $3; exit }')"
    if [ -n "$FFI" ] && [ -f "$FFI" ]; then wrong notpython "$FFI" "has no Py"; fi
    if [ -z "$bad" ]; then pass PL-08 "a library that is not that python3's is not loaded, and the block still runs"
    else fail PL-08 "a wrong library was not handled:$bad"; fi
    REL="$(cd "$W/junk" && PATH="bin:$PATH" "$NAAB" version | grep '^Python blocks')"
    NONE="$(cd "$W/junk/bin" && PATH=":$PATH" "$NAAB" version | grep '^Python blocks')"
    want="Python blocks: through python3 (python3 is in a relative PATH entry)"
    if [ "$REL" = "$want" ] && [ "$NONE" = "$want" ]; then pass PL-08r "a python3 in a relative PATH entry loads nothing into NAAb"
    else fail PL-08r "a relative PATH entry chose the library" "$REL
$NONE"; fi
fi

# ---- PL-09
mkdir -p "$W/off"
printf '{"version":"4.0","mode":"enforce","capabilities":{"shell":{"enabled":false}}}\n' > "$W/off/govern.json"
printf 'main {\n    print("V=" + string(<<python\n40 + 2\n>>\n))\n}\n' > "$W/off/v.naab"
run "$W/off" v.naab "$SHIM"
if [ "$RC" != 0 ] && ! grep -q 'V=' <<<"$OUT" && grep -q 'python execution denied by sandbox' <<<"$OUT$ERR" \
   && grep -qE 'does not name its version|NAAb has no embedded Python on Windows' <<<"$OUT$ERR"; then pass PL-09 "shell disabled: a separate Python is refused, and the refusal says why it is separate"
else fail PL-09 "a separate Python under a shell-off project (rc=$RC)" "$OUT$ERR"; fi
if [ "$EMBEDDED" = 1 ]; then
    run "$W/off" v.naab ""
    if [ "$RC" = 0 ] && grep -qx 'V=42' <<<"$OUT"; then pass PL-09c "CONTROL: the same project runs the block inside NAAb"
    else fail PL-09c "Python inside NAAb is refused under a shell-off project (rc=$RC)" "$OUT$ERR"; fi
else unm PL-09c "Python is not inside NAAb here"; fi

# ---- PL-10
mkdir -p "$W/lim"
printf '{"version":"4.0","mode":"enforce","languages":{"allowed":["python"]},"capabilities":{"shell":{"enabled":true},"filesystem":{"blocked_paths":["vault/"]}}}\n' > "$W/lim/govern.json"
cp "$W/a/hello.naab" "$W/lim/"
notice() { # PATH-DIR -> which binaries print the notice
    local who=""
    grep -q 'CONTRA-013' <<<"$(cd "$W/lim" && PATH="${1:+$1:}$PATH" "$NAAB" run hello.naab 2>&1)" && who="naab-lang"
    grep -q 'CONTRA-013' <<<"$(cd "$W/lim" && PATH="${1:+$1:}$PATH" "$GOV" lint hello.naab 2>&1)" && who="$who naab-gov"
    echo "$who"
    rm -rf "$W/lim/.naab_cache"
}
if [ ! -x "$GOV" ]; then unm PL-10 "naab-gov is not built"; unm PL-10c "naab-gov is not built"
else
    got="$(notice "$SHIM")"
    if [ "$got" = "naab-lang naab-gov" ]; then pass PL-10 "both binaries count python3 as a separate program"
    else fail PL-10 "the separate-program notice came from: ${got:-neither}"; fi
    if [ "$EMBEDDED" = 1 ]; then
        got="$(notice "")"
        if [ -z "$got" ]; then pass PL-10c "CONTROL: neither does when Python is inside NAAb"
        else fail PL-10c "the notice came from $got though Python is inside NAAb"; fi
    else unm PL-10c "Python is not inside NAAb here"; fi
fi

# ---- PL-11
# match (3.10) parses when the parse asks for the loaded version's syntax and
# not when it asks for an older one: the flag carries a version number.
printf 'main {\n    print("V=" + string(<<python\nmatch 3:\n    case 3:\n        x = 42\nx\n>>\n))\n}\n' > "$W/a/match.naab"
if [ "$EMBEDDED" = 1 ]; then
    run "$W/a" match.naab ""
    if grep -qx 'V=42' <<<"$OUT"; then pass PL-11 "a block may use the loaded Python's syntax"
    else fail PL-11 "the loaded Python's syntax is not accepted" "$OUT$ERR"; fi
else unm PL-11 "Python is not inside NAAb here"; fi

# ---- PL-12
if [ -z "$SHIM" ]; then unm PL-12 "naab-lang finds its own DLLs through PATH on Windows"
else
    mkdir -p "$W/empty"
    OUT="$(cd "$W/a" && env PATH="$W/empty" "$NAAB" run hello.naab 2>/dev/null)"; RC=$?
    OUT2="$(cd "$W/a" && env PATH="$W/empty" "$NAAB" run match.naab 2>&1)"; RC2=$?
    if [ "$RC" = 0 ] && grep -qx PL00_42 <<<"$OUT" && [ "$RC2" != 0 ] && ! grep -q 'V=' <<<"$OUT2" \
       && grep -q "'python3' could not be run" <<<"$OUT2"; then pass PL-12 "with no python3 a program runs, and a Python block says what is missing"
    else fail PL-12 "with no python3 (rc=$RC, block rc=$RC2)" "$OUT
$OUT2"; fi
fi

finish
