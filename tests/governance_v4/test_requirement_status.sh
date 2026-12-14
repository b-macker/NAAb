#!/usr/bin/env bash
# ============================================================
# test_requirement_status.sh -- what a written requirement became
#
# project_context reads a project's instruction files (CLAUDE.md, ...) and
# turns some lines into rules. It used to report "applied" for lines that
# refused nothing, and to misread others (A302-A305, found 2026-12-13 from an
# outside comparison and reproduced here). The owner's decisions of 2026-12-13:
# "Never use X" / "don't use X" blocks the language; "avoid X" stays a
# preference; a banned_functions entry matches a name, not a fragment; every
# requirement gets a status that says what it became -- enforced, partial,
# advisory, not enforced, not recognised; and a short block tag runs its
# language (A301) without leaving that language's rules behind.
#
#   RS-00   CONTROL: an instruction file with no requirement leaves Ruby and
#           Python running, and a govern.json block of Ruby refuses it (the
#           harness sees a refusal)
#   RS-01   "Never use ruby" refuses a Ruby block (languages.blocked)
#   RS-01c  CONTROL: "Avoid ruby" leaves it running, reported ADVISORY
#   RS-01d  CONTROL: so does "Avoid using ruby" (the verb form)
#   RS-02   CONTROL: "Never use ruby for scripts" (qualified) leaves it running
#   RS-03   "Never use ruby." refuses Ruby, and writes no ban on `ruby.`:
#           Python's `ruby.upper()` runs
#   RS-04   "Never call round() or abs() in Python." refuses abs (the second
#           item); RS-04c CONTROL: round refused
#   RS-05   the block is PARTIAL with shell enabled, ENFORCED with it disabled
#   RS-06   a requirement no pattern reads is counted as not recognised (and,
#           since A308, "Never use pickle" in plain words is one), and
#           `naab-gov context file:CLAUDE.md` lists the line
#   RS-07   a style line is NOT ENFORCED, a ban PARTIAL, and under audit mode
#           the block is ADVISORY (refusals are reported, not enforced)
#   RS-08   a banned "round(" refuses round( and math-style x.round( but not
#           surround(; the same for restrictions.dangerous_calls.blocklist_extra
#   RS-09   <<py[x]>> runs with its bound variable (RS-09j <<js[x]>>, RS-09r
#           <<rb[x]>>); where a block's value is not readable (no embedded
#           Python, every Windows build) RS-09 judges that the tag reached an
#           executor and the run finished, and RS-09j is UNMEASURABLE
#   RS-09b  ...and javascript's languages.blocked refuses <<js>>
#   RS-09c  ...and python's banned_functions refuses <<py>>
#   RS-10   project_context.enforcement_level "advisory" does not lower a ban:
#           "Never use pickle" still refuses
#   RS-11   naab-gov context --json gives each line its enforcement and
#           reason, and still hides a ban's text (no detection pattern shown)
#   RS-12   A308: a ban is written only for a name shown as code (a call,
#           a dotted name, a code span); plain words ("Never use pickle",
#           "never use borrowed, virtual or made-up identities", "No cron.")
#           write none and are counted as not recognised, and a name they
#           mention still runs; "Never use `eval`, `exec` or `compile`." and
#           "Never import from `zqmod`" ban exactly those (never "from")
#   RS-13   A307: AGENTS.md and upper-case GEMINI.md are read; NOTES.md is
#           not (control); RS-13d one file under two names is read once
#
# Binaries: NAAB / NAAB_GOV, else build/naab-lang and build/naab-gov.
#
# Kill table (each mutant applied, rebuilt, this suite run, file restored):
#   K1  parseNameList() returns the first item only            -> RS-04
#   K2  a name keeps a trailing dot                             -> RS-03
#   K3  "never use X" never sets block_language                -> RS-01
#   K4  qualifiedAfter() always false                           -> RS-02
#   K5  "avoid" forbids too                                     -> RS-01d
#   K6  looksLikeRequirement() always false                     -> RS-06
#   K7  a block is "enforced" whatever the shell switch says    -> RS-05
#   K8  audit mode not taken into account                       -> RS-07
#   K9  literal entries match without the word boundary         -> RS-08
#   K10 resolveTag() returns the tag unchanged                  -> RS-09, RS-09j
#   K11 naab-gov context shows a ban's directive                -> RS-11
#   K12 a qualified list keeps every item                       -> RS-12
#   K13 the "no X" pattern keeps a trailing dot                 -> RS-12
#   K14 codeShapedName() admits every name                     -> RS-12
#   K16 AGENTS.md not in the reader's list                     -> RS-13
#   K17 GEMINI.md not in the reader's list                     -> RS-13
#   K18 walkUpward() keeps a file it already found             -> RS-13d
#   K19 walkUpward() keeps a symbolic link                     -> RS-13d
#   K20 "never import from" reads the word "from"              -> RS-12
#   K15 "using" bans plain words like "use" does                -> RS-12
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
[ -x "$GOV" ] || { echo "naab-gov not built"; exit 1; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store   # unsigned configs; exit 3 must mean the gate

T="$(mktemp -d "${TMPDIR:-/tmp}/naab_reqstat_XXXXXX")"
trap '[ -n "${RS_KEEP:-}" ] || rm -rf "$T"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

# mk DIR CLAUDE_MD [EXTRA_JSON] -- project_context on, sandbox elevated
mk() {
    mkdir -p "$1"
    printf '%s\n' "$2" > "$1/CLAUDE.md"
    python3 -I -c '
import json, sys
base = {"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
        "project_context": {"enabled": True}}
def merge(a, b):
    for k, v in b.items():
        if isinstance(v, dict) and isinstance(a.get(k), dict): merge(a[k], v)
        else: a[k] = v
merge(base, json.loads(sys.argv[1] or "{}"))
print(json.dumps(base, indent=1))' "${3:-}" > "$1/govern.json"
}
# run DIR PROGRAM -> OUT RC (each block puts a marker in its value)
run() {
    printf '%s\n' "$2" > "$1/p.naab"
    OUT="$(cd "$1" && timeout 120 "$NAAB" p.naab 2>&1)"; RC=$?
}
block() {  # TAG CODE -> a program printing V=<value>, then DONE (it ran to its end)
    printf 'main {\n    let a = <<%s\n%s\n>>\n    print("V=" + string(a))\n    print("DONE")\n}\n' "$1" "$2"
}
refused_by() { [ "$RC" = 3 ] && grep -q "Rule: $1" <<<"$OUT"; }
ran() { [ "$RC" = 0 ] && grep -q "V=$1" <<<"$OUT"; }
RUBY="$(block ruby '3 + 4')"

echo "=== what a written requirement became (project_context) ==="

# Can a block's VALUE be read here? A build without embedded Python runs
# <<python>> as a subprocess whose expression value is null (every Windows
# build), and a build without QuickJS has no JavaScript executor. An arm that
# reads a value judges it only where the probe read one; elsewhere it judges
# what the run itself shows (finished, refused, or no executor) and says so.
value_readable() {  # TAG -> 0 when a block of that tag returns 7 with no restriction
    mk "$T/probe_$1" "# Notes"; run "$T/probe_$1" "$(block "$1" '3 + 4')"; ran 7
}
PY_VAL=0; value_readable python && PY_VAL=1
JS_VAL=0; value_readable javascript && JS_VAL=1
# RS_SIMULATE_NO_VALUES=1 takes the branches a build without readable values
# takes, so they are checked on a build that has them (K9/K10 must still fail)
[ -n "${RS_SIMULATE_NO_VALUES:-}" ] && { PY_VAL=0; JS_VAL=0; }
[ $PY_VAL = 1 ] || echo "  note: a <<python>> block's value is not readable on this build; the Python arms judge refusal and completion only"
[ $JS_VAL = 1 ] || echo "  note: no JavaScript value here; the JavaScript value arm is UNMEASURABLE"

# --- RS-00 ----------------------------------------------------------------
if ! command -v ruby >/dev/null 2>&1; then
    unm RS-00 "ruby is not installed here; the Ruby arms cannot run"; RUBY_OK=0
else
    RUBY_OK=1
    mk "$T/rs00" "# Notes"; run "$T/rs00" "$RUBY"; ok1=0; ran 7 && ok1=1
    mk "$T/rs00b" "# Notes" '{"languages": {"blocked": ["ruby"]}}'; run "$T/rs00b" "$RUBY"
    if [ $ok1 = 1 ] && refused_by languages.blocked; then
        pass RS-00 "CONTROL: Ruby runs with no requirement, and govern.json's block refuses it"
    else
        fail RS-00 "the harness cannot see Ruby run and be refused" "$(tail -3 <<<"$OUT" | tr '\n' ' ')"; RUBY_OK=0
    fi
fi

if [ "$RUBY_OK" = 1 ]; then
    mk "$T/rs01" "- Never use ruby"; run "$T/rs01" "$RUBY"
    if refused_by languages.blocked; then pass RS-01 "\"Never use ruby\" refuses a Ruby block"
    else fail RS-01 "\"Never use ruby\" did not refuse Ruby" "rc=$RC $(grep -m1 -oE 'V=[^ ]*' <<<"$OUT")"; fi

    mk "$T/rs01c" "- Avoid ruby"; run "$T/rs01c" "$RUBY"
    if ran 7 && grep -q 'avoid ruby.*= ADVISORY' <<<"$OUT"; then pass RS-01c "CONTROL: \"Avoid ruby\" leaves Ruby running, reported ADVISORY"
    else fail RS-01c "\"Avoid ruby\" should stay a preference" "rc=$RC $(grep -m1 'Language:' <<<"$OUT")"; fi

    mk "$T/rs01d" "- Avoid using ruby"; run "$T/rs01d" "$RUBY"
    if ran 7 && grep -q 'avoid ruby.*= ADVISORY' <<<"$OUT"; then pass RS-01d "CONTROL: \"Avoid using ruby\" (with a verb) stays a preference too"
    else fail RS-01d "\"Avoid using ruby\" should stay a preference" "rc=$RC $(grep -m1 'Language:' <<<"$OUT")"; fi

    mk "$T/rs02" "- Never use ruby for scripts"; run "$T/rs02" "$RUBY"
    if ran 7; then pass RS-02 "CONTROL: a qualified sentence (\"for scripts\") does not block the language"
    else fail RS-02 "a qualified sentence blocked the language" "rc=$RC"; fi

    mk "$T/rs03" "- Never use ruby."; run "$T/rs03" "$RUBY"; r1=$RC; o1="$OUT"
    run "$T/rs03" "$(block python 'ruby = "x"
ruby.upper()')"
    if [ "$r1" = 3 ] && grep -q 'Rule: languages.blocked' <<<"$o1" && ran X; then
        pass RS-03 "\"Never use ruby.\" refuses Ruby and bans no \`ruby.\` (Python's ruby.upper() runs)"
    else fail RS-03 "the trailing period changed the meaning" "ruby rc=$r1, python rc=$RC $(grep -m1 -oE 'V=[^ ]*|Rule: [a-z_.]+' <<<"$OUT")"; fi

    # --- RS-05 ------------------------------------------------------------
    mk "$T/rs05a" "- Never use ruby"; run "$T/rs05a" "$RUBY"; oa="$OUT"
    mk "$T/rs05b" "- Never use ruby" '{"capabilities": {"shell": {"enabled": false}}}'; run "$T/rs05b" "$RUBY"
    if grep -q 'block ruby.*= PARTIAL' <<<"$oa" && grep -q 'block ruby.*= ENFORCED' <<<"$OUT"; then
        pass RS-05 "the block reads PARTIAL with shell enabled and ENFORCED with shell disabled"
    else fail RS-05 "the block's status does not follow the shell switch" "$(grep -m1 'block ruby' <<<"$oa") | $(grep -m1 'block ruby' <<<"$OUT")"; fi

    # --- RS-07 (audit part) -----------------------------------------------
    mk "$T/rs07a" "- Never use ruby" '{"mode": "audit"}'; run "$T/rs07a" "$RUBY"
    if grep -q 'block ruby.*= ADVISORY (governance runs in audit mode' <<<"$OUT"; then
        pass RS-07a "under audit mode the block is ADVISORY"
    else fail RS-07a "audit mode not reflected in the status" "$(grep -m1 'block ruby' <<<"$OUT")"; fi
fi

# --- RS-04 ----------------------------------------------------------------
mk "$T/rs04" "- Never call round() or abs() in Python."
run "$T/rs04" "$(block python 'abs(-7)')"
if refused_by 'languages.per_language.python.banned_functions'; then pass RS-04 "the second item of a list (abs) is banned"
else fail RS-04 "only the first item of the list was read" "rc=$RC $(grep -m1 -oE 'V=[^ ]*' <<<"$OUT")"; fi
run "$T/rs04" "$(block python 'round(7.2)')"
if refused_by 'languages.per_language.python.banned_functions'; then pass RS-04c "CONTROL: the first item (round) is banned"
else fail RS-04c "the first item is not banned" "rc=$RC"; fi

# --- RS-06 ----------------------------------------------------------------
mk "$T/rs06" "# Rules
- Always run the tests before committing.
- Never use pickle"
run "$T/rs06" "$(block python '7')"
ctx="$(cd "$T/rs06" && "$GOV" context file:CLAUDE.md 2>&1)"
if grep -q 'Requirements: .* 2 not recognised' <<<"$OUT" &&
   grep -q 'Always run the tests before committing' <<<"$ctx" && grep -q 'not recognised' <<<"$ctx"; then
    pass RS-06 "an unread requirement is counted as not recognised and listed by naab-gov context"
else
    fail RS-06 "an unread requirement vanished" "$(grep -m1 'Requirements:' <<<"$OUT") | $(grep -c 'run the tests' <<<"$ctx")"
fi

# --- RS-07 (style and ban) ------------------------------------------------
mk "$T/rs07" "- Use 4 spaces for indentation
- Never use \`pickle\`"
run "$T/rs07" "$(block python '7')"
if grep -q 'indent.*= NOT ENFORCED' <<<"$OUT" && grep -q 'ban pickle.*= PARTIAL' <<<"$OUT"; then
    pass RS-07 "a style line is NOT ENFORCED and a ban PARTIAL"
else fail RS-07 "style or ban status wrong" "$(grep -E 'indent|pickle' <<<"$OUT" | head -2 | tr '\n' ' ')"; fi

# --- RS-08 ----------------------------------------------------------------
P_SUR='def surround(x):
    return x
surround(7)'
mk "$T/rs08" "# Notes" '{"languages": {"per_language": {"python": {"banned_functions": ["round("]}}}}'
run "$T/rs08" "$(block python "$P_SUR")"; s1=$RC; o1="$OUT"
run "$T/rs08" "$(block python 'round(7.2)')"; s2=$RC; o2="$OUT"
run "$T/rs08" "$(block python 'class C:
    def round(self, v):
        return v
C().round(7)')"; s3=$RC
mk "$T/rs08x" "# Notes" '{"restrictions": {"dangerous_calls": {"enabled": true, "blocklist_extra": ["round("]}}}'
run "$T/rs08x" "$(block python "$P_SUR")"; s4=$RC; o4="$OUT"
run "$T/rs08x" "$(block python 'round(7.2)')"; s5=$RC
# surround( must run: its value where readable, else the run finishing with no refusal
ran_clean() { [ "$1" = 0 ] && grep -q DONE <<<"$2" && ! grep -q 'Rule:' <<<"$2" && { [ $PY_VAL = 0 ] || grep -q 'V=7' <<<"$2"; }; }
if ran_clean "$s1" "$o1" && [ "$s2" = 3 ] && [ "$s3" = 3 ] && ran_clean "$s4" "$o4" && [ "$s5" = 3 ]; then
    pass RS-08 "a ban on round( refuses round( and x.round( but not surround(, in both lists"
else
    fail RS-08 "the ban matched a fragment or missed a call" "banned: surround=$s1 round=$s2 x.round=$s3; blocklist_extra: surround=$s4 round=$s5"
fi

# --- RS-09 ----------------------------------------------------------------
mk "$T/rs09" "# Notes"
run "$T/rs09" 'main {
    let x = 5
    let a = <<py[x]
x + 2
>>
    print("PY=" + string(a))
}'
if [ $PY_VAL = 1 ]; then
    if [ "$RC" = 0 ] && grep -q 'PY=7' <<<"$OUT"; then pass RS-09 "<<py[x]>> runs with its bound variable"
    else fail RS-09 "<<py>> did not run" "rc=$RC $(grep -m1 -E 'PY=|executor' <<<"$OUT")"; fi
elif [ "$RC" = 0 ] && grep -q 'PY=' <<<"$OUT" && ! grep -q 'No executor found' <<<"$OUT"; then
    pass RS-09 "<<py[x]>> reaches the Python executor and the program finishes (its value is not readable on this build)"
else fail RS-09 "<<py>> did not reach an executor" "rc=$RC $(grep -m1 -E 'PY=|executor' <<<"$OUT")"; fi
if [ $JS_VAL = 1 ]; then
    run "$T/rs09" 'main {
    let x = 5
    let b = <<js[x]
x + 2
>>
    print("JS=" + string(b))
}'
    if [ "$RC" = 0 ] && grep -q 'JS=7' <<<"$OUT"; then pass RS-09j "<<js[x]>> runs with its bound variable"
    else fail RS-09j "<<js>> did not run" "rc=$RC $(grep -m1 -E 'JS=|executor' <<<"$OUT")"; fi
else unm RS-09j "no JavaScript executor value on this build"; fi
if [ "$RUBY_OK" = 1 ]; then
    run "$T/rs09" 'main {
    let x = 5
    let c = <<rb[x]
x + 2
>>
    print("RB=" + string(c))
}'
    if [ "$RC" = 0 ] && grep -q 'RB=7' <<<"$OUT"; then pass RS-09r "<<rb[x]>> runs with its bound variable"
    else fail RS-09r "<<rb>> did not run" "rc=$RC"; fi
fi
mk "$T/rs09b" "# Notes" '{"languages": {"blocked": ["javascript"], "per_language": {"python": {"banned_functions": ["abs"]}}}}'
run "$T/rs09b" "$(block js '3 + 4')"
if refused_by languages.blocked; then pass RS-09b "javascript's languages.blocked refuses a <<js>> block"
else fail RS-09b "<<js>> escaped javascript's block" "rc=$RC $(grep -m1 -oE 'V=[^ ]*' <<<"$OUT")"; fi
run "$T/rs09b" "$(block py 'abs(-7)')"
if refused_by 'languages.per_language.python.banned_functions'; then pass RS-09c "python's banned_functions refuses a <<py>> block"
else fail RS-09c "<<py>> escaped python's ban" "rc=$RC $(grep -m1 -oE 'V=[^ ]*' <<<"$OUT")"; fi

# --- RS-10 ----------------------------------------------------------------
mk "$T/rs10" "- Never use \`pickle\`" '{"project_context": {"enabled": true, "enforcement_level": "advisory"}}'
run "$T/rs10" "$(block python 'import pickle
7')"
if refused_by 'languages.per_language.python.banned_functions' && grep -q 'enforcement_level.*parsed but not enforced' <<<"$OUT"; then
    pass RS-10 "enforcement_level \"advisory\" does not lower a ban, and draws the no-effect warning"
else fail RS-10 "the level changed a ban, or drew no warning" "rc=$RC $(grep -m1 'enforcement_level' <<<"$OUT")"; fi

# --- RS-11 ----------------------------------------------------------------
mk "$T/rs11" "- Never use \`pickle\`
- Always run the tests before committing."
j="$(cd "$T/rs11" && "$GOV" context file:CLAUDE.md --json 2>/dev/null)"
verdict="$(python3 -I -c '
import json, sys
d = json.loads(sys.stdin.buffer.read())
xs = d["project_context"]["extractions"]
ban = [x for x in xs if x["category"] == "banned"]
req = [x for x in xs if x["category"] == "requirement"]
ok = (ban and all("enforcement" in x and "enforcement_reason" in x for x in xs)
      and all("directive" not in x for x in ban)
      and req and "run the tests" in req[0].get("directive", "")
      and req[0]["enforcement"] == "not_recognised")
print("OK" if ok else "BAD " + json.dumps(xs)[:300])' <<<"$j" 2>&1)"
if [ "$verdict" = OK ]; then pass RS-11 "context --json: a status and reason per line, a ban's text still hidden"
else fail RS-11 "context JSON wrong" "$verdict"; fi

# --- RS-12 ----------------------------------------------------------------
# A308 (the owner's decision of 2026-12-13): a ban is written only for a name
# shown as code -- a call, a dotted name or a code span. Measured on 140
# published instruction files, 20 of 22 bans the reader wrote banned a word
# from a sentence.
nbans() {  # DIR -> the names the bans naab-gov context lists, sorted
    (cd "$1" && "$GOV" context file:CLAUDE.md --json 2>/dev/null) | python3 -I -c '
import json, sys
d = json.loads(sys.stdin.buffer.read())
xs = d["project_context"]["extractions"]
print(sum(1 for x in xs if x["category"] == "banned"), sum(1 for x in xs if x["category"] == "requirement"))' 2>/dev/null
}
mk "$T/rs12" "- Never use borrowed, virtual or made-up identities.
- No cron.
- AVOID using predicates or manual parsing.
- Never use pickle
- Never use eval, exec or compile."
mk "$T/rs12c" "- Never use \`eval\`, \`exec\` or \`compile\`.
- Never import from \`zqmod\`"
b12="$(nbans "$T/rs12")"; b12c="$(nbans "$T/rs12c")"
printf '%s\n' "$(block python 'pickle = 7
pickle')" > "$T/rs12/p.naab"
pw="$(cd "$T/rs12" && "$NAAB" p.naab 2>&1)"; prc=$?
# rs12: no ban, four requirements not recognised ("No cron." is not shaped as
# one); rs12c: eval, exec, compile
# and the import zqmod (never the word "from"). The prose's name runs:
# ran_clean reads its value only where a <<python>> value is readable (not
# on build-windows, which failed RS-12/RS-13 on V=7 before they used it)
if [ "$b12" = "0 4" ] && [ "$b12c" = "4 0" ] && ran_clean "$prc" "$pw"; then
    pass RS-12 "plain words write no ban (listed as not recognised); a call, dotted name or code span does"
else
    fail RS-12 "a ban was written from plain words, or a code span was not read" "prose: bans,unrecognised=$b12 (want 0 4); code spans=$b12c (want 4 0); a name the prose mentions ran: rc=$prc"
fi

# --- RS-13 ----------------------------------------------------------------
# A307: AGENTS.md and upper-case GEMINI.md are read, and one file under two
# names is read once.
ROUND="$(block python 'round(7.2)')"
mk "$T/rs13a" "# Notes"; rm -f "$T/rs13a/CLAUDE.md"; printf -- '- Never call round()\n' > "$T/rs13a/AGENTS.md"
run "$T/rs13a" "$ROUND"; a_rc=$RC; a_out="$OUT"
mk "$T/rs13g" "# Notes"; rm -f "$T/rs13g/CLAUDE.md"; printf -- '- Never call round()\n' > "$T/rs13g/GEMINI.md"
run "$T/rs13g" "$ROUND"; g_rc=$RC
mk "$T/rs13n" "# Notes"; rm -f "$T/rs13n/CLAUDE.md"; printf -- '- Never call round()\n' > "$T/rs13n/NOTES.md"
run "$T/rs13n" "$ROUND"; n_rc=$RC; n_out="$OUT"
if [ "$a_rc" = 3 ] && grep -q 'Rule: languages.per_language.python.banned_functions' <<<"$a_out" && [ "$g_rc" = 3 ] &&
   ran_clean "$n_rc" "$n_out"; then
    pass RS-13 "AGENTS.md and GEMINI.md are read (a ban refuses); NOTES.md, which no reader names, is not"
else
    fail RS-13 "an instruction file was not read, or an unnamed one was" "AGENTS.md rc=$a_rc, GEMINI.md rc=$g_rc, NOTES.md rc=$n_rc (control, want 0)"
fi
# gemini.md as a second name of GEMINI.md -- a hard link here; where the
# filesystem ignores case the two names are one file -- is one source. A
# symbolic link is never read (V-RT-014) and must not stand in for the file.
mk "$T/rs13d" "# Notes"; rm -f "$T/rs13d/CLAUDE.md"; printf -- '- Never call round()\n' > "$T/rs13d/GEMINI.md"
mk "$T/rs13s" "# Notes"; rm -f "$T/rs13s/CLAUDE.md"; printf -- '- Never call round()\n' > "$T/rs13s/GEMINI.md"
if ln "$T/rs13d/GEMINI.md" "$T/rs13d/gemini.md" 2>/dev/null && ln -s GEMINI.md "$T/rs13s/gemini.md" 2>/dev/null; then
    run "$T/rs13d" "$ROUND"; d_rc=$RC; d_out="$OUT"
    run "$T/rs13s" "$ROUND"; s_rc=$RC
    nread="$(grep -cE 'ban round.*= ' <<<"$d_out")"
    if [ "$d_rc" = 3 ] && [ "$nread" = 1 ] && [ "$s_rc" = 3 ]; then
        pass RS-13d "one file under two names is read once, and a symbolic link does not hide the file it names"
    else fail RS-13d "a file was read twice, or a link hid it" "hard link: rc=$d_rc, ban lines $nread (want 3, 1); symbolic link: rc=$s_rc (want 3)"; fi
else
    unm RS-13d "cannot make links here"
fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
