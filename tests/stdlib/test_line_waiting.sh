#!/usr/bin/env bash
# ============================================================
# test_line_waiting.sh -- io.line_waiting() tells pasted lines from typed ones (A427)
#
# THE FAILURE THIS CATCHES
#
# A program that reads a line at a time cannot see that thirty lines came at once:
# examples/codebase_qa took a paste for thirty questions and made a request of each.
# io.line_waiting([milliseconds]) says whether another line is already there, and only
# for a terminal: of a file or a pipe every line is there from the start, so a program
# fed by a script would see one paste.
#
# A terminal cannot be faked with a pipe, so tests/helpers/typed.py makes a real one
# and types into it. Where there is none to be had (Windows), those arms read
# UNMEASURABLE, and LW-04 and LW-05 still run.
#
#   LW-00  CONTROL: what is typed into the terminal reaches the program
#   LW-01  lines typed one after the other: none is waiting after any of them.
#          Lines that come at once: one is waiting after each but the last, an
#          empty line among them counts, and none is lost
#   LW-02  it waits as long as it was told, no longer than the line takes, and the
#          line is still there to be read; without a number it does not wait
#   LW-03  the end of the input (Ctrl-D) is no line, and after it there is none,
#          whatever is typed. A Ctrl-D that is there together with the line before it
#          may count as a line on a Mac, which has nothing to tell the two apart; the
#          arm says what it did. The line read for it is then "", with io.at_end()
#   LW-04  a pipe, a file and /dev/null: none, though lines are there; and the
#          same lines are read as ever
#   LW-05  a number it does not take is refused with what it takes
#   Each arm on both engines.
#
# PLANTED FAULTS (by hand, 2027-01-02), and the arm each turned red on both engines:
#   any input taken for a terminal                                  LW-04
#   the end of the input taken for a line                           LW-03
#   waiting after the end of the input                              LW-03
#   the number not used; the whole time waited though a line came;
#   a wait without a number                                         LW-02
#   every number taken                                              LW-05
# LW-04 had three short lines at first, which one read takes: the first fault passed.
# Not planted: going on after a signal. No signal reached a waiting program here.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB:-$SCRIPT_DIR/../../build/naab-lang}"
# shellcheck source=../helpers/trust_setup.sh
. "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
TYPED="$SCRIPT_DIR/../helpers/typed.py"
W="$(mktemp -d)"; trap 'rm -r "$W"' EXIT
PASSED=0; FAILED=0; SKIPPED=0
pass() { echo "  PASS $1: $2"; PASSED=$((PASSED+1)); }
fail() { echo "  FAIL $1: $2"; printf '%s\n' "${3:-}" | sed 's/^/      /'; FAILED=$((FAILED+1)); }
skip() { echo "  UNMEASURABLE $1: $2"; SKIPPED=$((SKIPPED+1)); }
[ -x "$NAAB" ] || { echo "FAIL: no naab-lang at $NAAB"; exit 1; }

cat > "$W/lines.naab" <<'N'
use io
main {
    io.write("ready\n")
    while true {
        let line = io.read_line()
        if line == "" && io.at_end() {
            io.write("end:" + string(io.line_waiting(1000)) + "\n")
            break
        }
        io.write("<" + line + ":" + string(io.line_waiting(100)) + ">\n")
        if line == "stop" { break }
    }
}
N
cat > "$W/wait.naab" <<'N'
use io
use time
main {
    io.write("ready\n")
    let now = io.line_waiting()
    let soon = false
    let took = 0
    let tries = 0
    while !soon && tries < 10 {      // a busy machine may type later than it was told
        let t = time.now_millis()
        soon = io.line_waiting(1000)
        took = time.now_millis() - t
        tries = tries + 1
    }
    io.write("now:" + string(now) + " soon:" + string(soon) + " early:" + string(took < 1000) + " line:" + io.read_line() + "\n")
    let t = time.now_millis()
    let none = io.line_waiting(300)
    took = time.now_millis() - t
    io.write("none:" + string(none) + " waited:" + string(took >= 290) + "\n")
}
N
# in_terminal ENGINE PROGRAM STEPS -> OUT, RC
in_terminal() {
    printf '%s' "$3" > "$W/steps.json"
    # shellcheck disable=SC2086
    OUT="$(python3 "$TYPED" 20 "$W/steps.json" "$NAAB" run $1 --no-governance "$W/$2" 2>&1)"; RC=$?
}
seen() { grep -oE '<[a-z ]*:(true|false)>|end:[a-z]+' <<<"$OUT" | tr '\n' ' '; }

for engine in "" "--tree-walk"; do
    on="${engine:-vm}"
    in_terminal "$engine" lines.naab '[{"see": "ready"}, "stop\n"]'
    if [ "$RC" = 99 ]; then
        for arm in LW-00 LW-01 LW-02 LW-03; do skip "$arm/$on" "there is no terminal to be had here"; done
    else
        if [ "$RC" = 0 ] && grep -q '^<stop:' <<<"$OUT"; then pass "LW-00/$on" "control: what is typed reaches the program"
        else fail "LW-00/$on" "the terminal (exit $RC)" "$OUT"; fi

        in_terminal "$engine" lines.naab '[{"see": "ready"}, "one\n", {"see": "<one:"}, "two\n", {"see": "<two:"}, {"wait": 0.3}, "a b\n\nc\nstop\n"]'
        want='<one:false> <two:false> <a b:true> <:true> <c:true> <stop:false> '
        if [ "$RC" = 0 ] && [ "$(seen)" = "$want" ]; then pass "LW-01/$on" "typed lines are seen one by one, pasted ones together"
        else fail "LW-01/$on" "typed or pasted (exit $RC)" "got  $(seen)"$'\n'"want $want"; fi

        in_terminal "$engine" wait.naab '[{"see": "ready"}, {"wait": 0.4}, "late\n"]'
        if [ "$RC" = 0 ] && grep -q '^now:false soon:true early:true line:late$' <<<"$OUT" && grep -q '^none:false waited:true$' <<<"$OUT"; then
            pass "LW-02/$on" "it waits for a line as long as it was told, and leaves it to be read"
        else fail "LW-02/$on" "how long it waits (exit $RC)" "$OUT"; fi

        in_terminal "$engine" lines.naab '[{"see": "ready"}, "last\n\u0004", {"wait": 0.3}, "late\n"]'
        said="$(seen)"
        if [ "$RC" = 0 ] && [ "$said" = "<last:false> end:false " ]; then pass "LW-03/$on" "the end of the input is no line, and no line is waiting after it"
        elif [ "$RC" = 0 ] && [ "$(uname -s)" = Darwin ] && [ "$said" = "<last:true> end:false " ]; then
            pass "LW-03/$on" "no line is waiting after the end of the input; this Mac counts a Ctrl-D that comes with a line as one more"
        else fail "LW-03/$on" "after Ctrl-D (exit $RC)" "$OUT"; fi
    fi

    # More than one read takes, so that lines are still waiting behind the one just read
    { echo a; for _ in $(seq 1500); do echo "a line of some length"; done; echo stop; } > "$W/in.txt"; bad=""
    # Windows ends lines with a CR too; pipefail keeps the exit status of naab-lang
    # shellcheck disable=SC2086
    run() { timeout 20 "$NAAB" run $engine --no-governance "$W/$1" 2>&1 | tr -d '\r'; }
    all_false() { [ "$(grep -c ':false>$' <<<"$OUT")" = 1502 ] && ! grep -q ':true' <<<"$OUT" && grep -q '^<stop:false>$' <<<"$OUT"; }
    OUT="$(run lines.naab < <(cat "$W/in.txt"))"; all_false || bad="$bad pipe:$(grep -c ':true' <<<"$OUT")"
    OUT="$(run lines.naab < "$W/in.txt")"; all_false || bad="$bad file:$(grep -c ':true' <<<"$OUT")"
    OUT="$(run lines.naab < /dev/null)"; [ "$(seen)" = "end:false " ] || bad="$bad null:$(seen)"
    if [ -z "$bad" ]; then pass "LW-04/$on" "for a pipe, a file and /dev/null the answer is no, and the lines are read as ever"
    else fail "LW-04/$on" "no terminal:$bad" "$(tail -3 <<<"$OUT")"; fi

    bad=""
    for given in -1 1001 '"100"' 1.5 '1, 2' 1000 0; do
        printf 'use io\nmain { io.write("said:" + string(io.line_waiting(%s)) + "\\n") }\n' "$given" > "$W/bad.naab"
        OUT="$(run bad.naab < /dev/null)"; RC=$?
        case "$given" in
            1000|0) [ "$RC" = 0 ] && grep -q '^said:false$' <<<"$OUT" || bad="$bad c:$given" ;;
            *) [ "$RC" = 1 ] && grep -q 'io.line_waiting() takes how long to wait' <<<"$OUT" && grep -q 'from 0 to 1000' <<<"$OUT" || bad="$bad $given:exit=$RC" ;;
        esac
    done
    if [ -z "$bad" ]; then pass "LW-05/$on" "what it does not take is refused with what it takes"
    else fail "LW-05/$on" "its number:$bad" "$OUT"; fi
done

echo ""; echo "  $PASSED passed, $FAILED failed, $SKIPPED unmeasurable"
[ "$FAILED" -eq 0 ]
