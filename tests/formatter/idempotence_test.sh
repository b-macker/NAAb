#!/usr/bin/env bash
# naab-lang fmt: a formatted file means the same program, or the file is left
# alone (A247, Bundle 23 PR 3).
#
# The formatter prints the program's AST, and it printed what it could not
# print as a comment (`/* unknown statement */`, `/* iterator */`, ...),
# dropped what it did not print at all (a nested fn, grouping parentheses,
# comments), said "Formatted" and exited 0 -- the formatted program then failed
# to parse, or ran and computed something else ((1 + 2) * 3 became 1 + 2 * 3).
# Now the formatted text is compared with the source before anything is
# written (`naab::formatter::unfaithfulPoint()`: the source's tokens, `///`
# comments included, against the output's, ignoring only newlines, semicolons
# and a trailing comma before a closing bracket; ordinary comments by count);
# on any difference `fmt` exits 1 and the file is unchanged. A nested fn is
# printed.
#
# This file was the formatter's only test, registered in no runner, and it
# compared the twice-formatted copy with one never formatted. Each arm here
# reads the file on disk and, where the file was formatted, runs both versions
# and compares their output.
#
# Arms:
#   FM-00  control: a program of printable constructs is formatted, runs with
#          the same output, and a second format changes nothing
#   FM-01  a nested fn is printed (A247), and the program runs the same
#   FM-02  grouping parentheses: refused, file unchanged (was 9 -> 7)
#   FM-03  an ordinary comment: refused, file unchanged (was dropped)
#   FM-04  a /// doc comment (governance reads @intent): refused
#   FM-05  a construct the printer does not know: refused, no placeholder
#   FM-06  --check on a file it cannot print: exit 1, says so, file unchanged
#   FM-07  positions that printed a placeholder (for/while/if/return/let/throw
#          with a general expression) are printed and run the same
#   FM-08  string escapes (quote, backslash, newline, tab, \${, ${...})
#   FM-09  default parameter values and annotations: kept, none added
#   FM-10  the error names the line it stopped at
#   FM-11  the tokens match but the formatted text does not parse (the
#          printer wraps a 3-field struct literal, which NAAb does not accept
#          across lines): refused by the re-read, file unchanged
#   FM-13  bare and quoted dict keys keep their spelling, and the program runs
#          the same (FM-13b reads the spelling in the file)
#   FM-12  several files (A262): every one is checked or formatted, and the
#          exit is 1 when any needs formatting or is refused -- the command
#          kept only the last name, so `fmt --check bad.naab good.naab` was 0
#
# Kill table (each applied alone to src/formatter/formatter.cpp -- K9 to
# src/cli/main.cpp -- naab-lang and naab_unit_tests rebuilt, this suite and the
# FF unit tests run; observed 2026-12-05, every mutant killed):
#   K1  the check not called (format() returns the printed text)
#       -> FM-02 FM-02c FM-03 FM-04 FM-05 FM-06 FM-10 FM-11 FM-11b
#   K2  ordinary comments not counted        -> FM-03; FF.CommentDropped, FF.CommentKindsCounted
#   K3  /// COMMENT tokens skipped            -> FM-04; FF.DocCommentDropped
#   K4  the nested fn case removed            -> FM-01
#   K5  every comma ignored, not only a trailing one -> FF.InnerCommaDroppedRefused
#   K6  the narrow switch restored at `for`   -> FM-07
#   K7  string values written unescaped       -> FM-08
#   K8  every parameter written with a type   -> FM-00 FM-01 FM-07 FM-09
#   K9  the CLI ignores hasError() (writes "") -> FM-02 FM-02c FM-03 FM-04 FM-05 FM-06 FM-10 FM-11 FM-11b
#   K10 the re-read (parse) step removed      -> FM-11 FM-11b; FF.RereadRefusesUnparseable
#   K11 only the last file name used (A262)   -> FM-12 FM-12b
#   K12 every dict key printed quoted          -> FM-13; FF.BareDictKeyKept; test_const_binding.sh CB-13
#   K13 the re-read not given its own tokens   -> FM-13; FF.BareDictKeyKept; test_const_binding.sh CB-13
#   (FM-13b stays green under both: a refused file keeps its spelling. It is
#   there for a formatter that writes a key's spelling differently and passes.)
# Red before the fix: 13 of 14 arms (FM-00 is the control that passes either
# way); FM-11 was added after.

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="$ROOT/build/naab-lang"
source "$ROOT/tests/helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL $1"; FAIL=$((FAIL + 1)); }
skip() { echo "  UNMEASURABLE $1"; SKIP=$((SKIP + 1)); }

if [ ! -x "$NAAB" ]; then
    echo "naab-lang not built at $NAAB -- UNMEASURABLE, not a pass"
    exit 1
fi

W="$(mktemp -d "${TMPDIR:-/tmp}/naab_fmt.XXXXXX")"
trap 'rm -rf "$W"' EXIT
cd "$W"

# run FILE -> stdout+stderr of the program (no govern.json here, so waived)
run() { "$NAAB" run --no-governance "$1" 2>&1 | tr -d '\r'; }

# fmt_case NAME: writes $NAME.naab from stdin, keeps $NAME.orig, formats it.
# Sets RC (fmt's exit), OUT (fmt's output), SAME (1 if the file is unchanged).
fmt_case() {
    cat > "$1.naab"
    cp "$1.naab" "$1.orig"
    OUT="$("$NAAB" fmt "$1.naab" 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}
    if cmp -s "$1.naab" "$1.orig"; then SAME=1; else SAME=0; fi
}

# refused NAME ARM: fmt exited non-zero, the file is byte-identical, no
# placeholder was written, and the message says the file was left unchanged.
refused() {
    if [ "$RC" -ne 0 ] && [ "$SAME" = 1 ] && grep -q 'left unchanged' <<<"$OUT" \
       && ! grep -q 'unknown statement\|/\* iterator \*/' "$1.naab"; then
        pass "$2"
    else
        fail "$2 (rc=$RC same=$SAME)"; printf '%s\n' "$OUT" | head -8 | sed 's/^/      /'
        diff "$1.orig" "$1.naab" | head -10 | sed 's/^/      /'
    fi
}

# formatted_same NAME ARM MARKER: fmt exited 0, the formatted program runs with
# the original's output (which must contain MARKER: the program really ran),
# and a second format leaves the file as the first left it.
formatted_same() {
    local before after
    before="$(run "$1.orig")"
    if ! grep -qF -- "$3" <<<"$before"; then
        skip "$2 (the original program did not print '$3' -- fixture or interpreter broken)"
        printf '%s\n' "$before" | head -5 | sed 's/^/      /'
        return
    fi
    after="$(run "$1.naab")"
    cp "$1.naab" "$1.once"
    "$NAAB" fmt "$1.naab" >/dev/null 2>&1; local rc2=$?
    if [ "$RC" -eq 0 ] && [ "$before" = "$after" ] && [ "$rc2" -eq 0 ] && cmp -s "$1.naab" "$1.once"; then
        pass "$2"
    else
        fail "$2 (fmt rc=$RC, second rc=$rc2)"
        printf '%s\n' "$OUT" | head -6 | sed 's/^/      fmt: /'
        diff <(printf '%s\n' "$before") <(printf '%s\n' "$after") | head -6 | sed 's/^/      run: /'
        diff "$1.once" "$1.naab" | head -6 | sed 's/^/      2nd: /'
    fi
}

echo "=== naab-lang fmt: same program, or file unchanged (A247) ==="

# ---- FM-00 control -------------------------------------------------------
fmt_case c00 <<'EOF'
fn add(a, b) {
    return a + b
}

main {
    let total = add(2, 3)
    if total > 4 {
        print("FM00 big ${total}")
    } else {
        print("FM00 small")
    }
}
EOF
formatted_same c00 "FM-00 printable program formatted, same output, idempotent" "FM00 big 5"

# ---- FM-01 nested fn (A247) ----------------------------------------------
fmt_case c01 <<'EOF'
fn outer(x) {
    fn inner(y) {
        return y + 1
    }
    return inner(x)
}

main {
    print("FM01 ${outer(41)}")
}
EOF
formatted_same c01 "FM-01 nested fn printed, same output" "FM01 42"
if [ "$RC" -eq 0 ] && grep -q 'Formatted' <<<"$OUT" && grep -q 'fn inner' c01.naab; then
    pass "FM-01b the nested fn is in the formatted file"
else fail "FM-01b nested fn missing"; fi

# ---- FM-02 grouping parentheses ------------------------------------------
fmt_case c02 <<'EOF'
main {
    let r = (1 + 2) * 3
    print("FM02 ${r}")
}
EOF
refused c02 "FM-02 grouping parentheses refused, file unchanged"
if grep -q 'FM02 9' <<<"$(run c02.naab)"; then pass "FM-02c the program still computes 9"
else fail "FM-02c program no longer computes 9"; fi

# ---- FM-03 ordinary comment ----------------------------------------------
fmt_case c03 <<'EOF'
main {
    // keep me
    print("FM03")
}
EOF
refused c03 "FM-03 ordinary comment refused, file unchanged"

# ---- FM-04 /// doc comment -----------------------------------------------
fmt_case c04 <<'EOF'
/// @intent add two numbers
fn add(a, b) {
    return a + b
}

main {
    print("FM04 ${add(1, 2)}")
}
EOF
refused c04 "FM-04 /// doc comment refused, file unchanged"

# ---- FM-05 a construct the printer does not know --------------------------
fmt_case c05 <<'EOF'
main {
    let f = fn(x) { return x * 2 }
    print("FM05 ${f(4)}")
}
EOF
refused c05 "FM-05 lambda (not printable) refused, no placeholder written"

# ---- FM-06 --check on a file it cannot print ------------------------------
cp c02.orig c06.naab; cp c06.naab c06.orig
OUT="$("$NAAB" fmt --check c06.naab 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}
if cmp -s c06.naab c06.orig; then SAME=1; else SAME=0; fi
if [ "$RC" -ne 0 ] && [ "$SAME" = 1 ] && grep -q 'cannot format' <<<"$OUT" \
   && ! grep -q 'needs formatting\|already formatted' <<<"$OUT"; then
    pass "FM-06 --check reports it cannot format the file"
else
    fail "FM-06 --check (rc=$RC same=$SAME)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/      /'
fi

# ---- FM-07 positions that printed a placeholder ---------------------------
fmt_case c07 <<'EOF'
fn first(items) {
    return items.get(0)
}

fn check(x) {
    if x == 0 {
        throw "FM07 zero"
    }
    return x
}

main {
    let words = ["a", "b"]
    let n = words.length()
    for w in ["x", "y"] {
        print("FM07 ${w}")
    }
    let i = 0
    while i < n {
        i = i + 1
    }
    if not words.contains("z") {
        print("FM07 i=${i} first=${first(words)}")
    }
    try {
        check(0)
    } catch (e) {
        print("FM07 caught")
    }
}
EOF
formatted_same c07 "FM-07 general expressions in for/while/if/return/let printed" "FM07 i=2 first=a"

# ---- FM-08 string escapes -------------------------------------------------
fmt_case c08 <<'EOF'
main {
    let name = "w"
    print("FM08 q=\" b=\\ t=[\t] n=[\n] d=\${x} i=${name}")
}
EOF
formatted_same c08 "FM-08 escapes survive formatting" "FM08 q=\" b=\\"

# ---- FM-09 defaults and annotations ---------------------------------------
fmt_case c09 <<'EOF'
fn scale(x, factor = 3) {
    return x * factor
}

fn twice(n: int) -> int {
    return n * 2
}

main {
    print("FM09 ${scale(2)} ${scale(2, 5)} ${twice(4)}")
}
EOF
formatted_same c09 "FM-09 default values kept, program runs the same" "FM09 6 10 8"
if [ "$RC" -eq 0 ] && grep -q 'Formatted' <<<"$OUT" \
   && grep -q 'fn scale(x, factor = 3)' c09.naab && grep -q 'n: int' c09.naab \
   && ! grep -q 'any?' c09.naab; then
    pass "FM-09b no annotation added, written ones kept"
else
    fail "FM-09b annotations"; head -8 c09.naab | sed 's/^/      /'
fi

# ---- FM-10 the error names the line ---------------------------------------
fmt_case c10 <<'EOF'
main {
    print("FM10 a")
    let r = (2 + 2) * 2
}
EOF
if [ "$RC" -ne 0 ] && grep -qi 'line 3' <<<"$OUT"; then pass "FM-10 the refusal names line 3"
else fail "FM-10 (rc=$RC)"; printf '%s\n' "$OUT" | head -6 | sed 's/^/      /'; fi

# ---- FM-11 same tokens, text that does not parse --------------------------
fmt_case c11 <<'EOF'
struct P {
    x: int,
    y: int,
    z: int,
}

main {
    let p = P { x: 1, y: 2, z: 3 }
    print("FM11 ${p.y}")
}
EOF
refused c11 "FM-11 wrapped struct literal (does not parse) refused, file unchanged"
if grep -q 'does not parse' <<<"$OUT"; then pass "FM-11b refused by the re-read, not the token comparison"
else fail "FM-11b reason"; printf '%s\n' "$OUT" | head -4 | sed 's/^/      /'; fi

# ---- FM-13 dict keys keep their spelling ----------------------------------
# A bare key ({k: 4}, a keyword name too) and a quoted one ("q": 1) are the
# same string key to the parser; the printer kept neither spelling apart, so
# a bare key read as a changed token and the file was refused (test_const_
# binding.sh CB-13 on build-linux and Build & Test at cdd0f258).
fmt_case c13 <<'EOF'
main {
    let d = {k: 4, "q": 1, type: 2}
    print("FM13 " + string(d.get("k") + d.get("q") + d.get("type")))
}
EOF
formatted_same c13 "FM-13 bare and quoted dict keys keep their spelling" "FM13 7"
if grep -qF '{k: 4, "q": 1, type: 2}' c13.naab; then pass "FM-13b the formatted file writes k and type bare, q quoted"
else fail "FM-13b spelling"; sed 's/^/      /' c13.naab | head -4; fi

# ---- FM-12 several files (A262) -------------------------------------------
printf 'main {\n  print("FM12")\n}\n' > d12bad.naab
printf 'main {\n    print("FM12")\n}\n' > d12good.naab
cp d12bad.naab d12bad.orig
OUT="$("$NAAB" fmt --check d12bad.naab d12good.naab 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}
if [ "$RC" -ne 0 ] && grep -q 'd12bad.naab needs formatting' <<<"$OUT" \
   && grep -q 'd12good.naab is already formatted' <<<"$OUT"; then
    pass "FM-12 --check reports each file; exit 1 when the first needs formatting"
else
    fail "FM-12 (rc=$RC)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/      /'
fi
cp c02.orig d12refused.naab
OUT="$("$NAAB" fmt d12refused.naab d12bad.naab 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}
if [ "$RC" -ne 0 ] && cmp -s d12refused.naab c02.orig && ! cmp -s d12bad.naab d12bad.orig \
   && grep -q 'Formatted: d12bad.naab' <<<"$OUT"; then
    pass "FM-12b a refused file is left alone, the next is formatted, exit 1"
else
    fail "FM-12b (rc=$RC)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/      /'
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ] && [ "$SKIP" -eq 0 ]
