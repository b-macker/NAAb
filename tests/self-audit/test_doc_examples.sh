#!/bin/bash
# The documents say what NAAb does: every example runs, every link resolves, every
# listed function exists.
#
# doc_examples.py runs each ```naab block of a document and compares what it prints
# with the block's own `// Output:` comments; it loads each govern.json block.
# doc_facts.py checks the names the documents list against the source and the binary.
#
#   DE-00   CONTROL: a right document passes
#   DE-00a  CONTROL: a wrong output, b a failing example, c an example marked as an
#           error that runs, d a setting the engine does not read: each is reported
#   DE-00e  CONTROL: an interpreter that does nothing is not a pass (exit 2)
#   DE-01   the book            DE-02  the reference documents and guides
#   DE-03   every relative link and heading link resolves (c: a broken one is reported)
#   DE-04   API_REFERENCE.md lists every function of every module, and none that is
#           not there (c: a made-up function is reported)
#   DE-05   the two copies of CLAUDE-TEMPLATE.md are the same file
#   DE-06   the language scores: page, template and scorer agree (c: a row the scorer
#           never looks up is reported)
#
# An example in a language this machine cannot run is skipped and named.
#
# Kill table (observed 2026-12-23, one mistake planted in a document at a time):
#   a changed output in the book           DE-01
#   a misspelled setting in a guide        DE-02
#   a link to a file that is not there     DE-03
#   a function under a wrong name          DE-04
#   one copy of CLAUDE-TEMPLATE.md edited  DE-05
#   a score that differs from the template DE-06
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$ROOT/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1"; [ -n "${2:-}" ] && head -12 <<<"$2" | sed 's/^/        /' | cut -c1-240; FAIL=$((FAIL+1)); }
skip() { echo "  SKIP: $1"; SKIP=$((SKIP+1)); }
echo "=== The documents' examples and facts ==="
[ -x "$NAAB" ] || { echo "  FAIL: naab-lang not built"; exit 1; }
if [ -n "${WINDIR:-}" ]; then
    skip "UNMEASURABLE on Windows: the documents are the same files everywhere, and Linux checks them"
    echo "  Results: 0 passed, 0 failed, 1 skipped"; exit 0
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_doc_XXXXXX")"
trap 'rm -rf "$W"' EXIT
cd "$ROOT" || exit 1
examples() { python3 "$SCRIPT_DIR/doc_examples.py" --naab "${BIN:-$NAAB}" "$@" 2>&1; }
facts() { python3 "$SCRIPT_DIR/doc_facts.py" "$@" 2>&1; }

F='```'
doc() { printf '%b\n' "$2" > "$W/$1.md"; }
doc right "${F}naab\nmain {\n    print(1 + 1)    // Output: 2\n}\n${F}\n\n<!-- example: error -->\n${F}naab\nmain { throw \"x\" }\n${F}\n\n${F}json\n{\"version\": \"5.0\", \"mode\": \"enforce\", \"languages\": {\"allowed\": [\"python\"]}}\n${F}"
doc a "${F}naab\nmain {\n    print(1 + 1)    // Output: 3\n}\n${F}"
doc b "${F}naab\nmain { throw \"x\" }\n${F}"
doc c "<!-- example: error -->\n${F}naab\nmain { print(1) }\n${F}"
doc d "${F}json\n{\"version\": \"5.0\", \"mode\": \"enforce\", \"languages\": {\"alowed\": [\"python\"]}}\n${F}"
OUT=$(examples "$W/right.md"); RC=$?
if [ "$RC" -eq 0 ] && grep -q "ok=3 fail=0" <<<"$OUT"; then pass "DE-00: control: a right document passes"
else fail "DE-00: a right document does not pass (rc=$RC); nothing below means anything" "$OUT"; fi
for k in a b c d; do
    OUT=$(examples "$W/$k.md"); RC=$?
    [ "$RC" -eq 1 ] && pass "DE-00$k: control: reported" || fail "DE-00$k: not reported (rc=$RC)" "$OUT"
done
printf '#!/bin/sh\nexit 0\n' > "$W/dead"; chmod +x "$W/dead"
OUT=$(BIN="$W/dead" examples "$W/right.md"); RC=$?
[ "$RC" -eq 2 ] && pass "DE-00e: control: a dead interpreter is not a pass" || fail "DE-00e: rc=$RC" "$OUT"

run_docs() {    # ARM NAME FILE...
    local arm="$1" name="$2"; shift 2
    local out rc; out=$(examples "$@"); rc=$?
    if [ "$rc" -eq 0 ]; then
        pass "$arm: $name: $(grep -o 'ok=[0-9]*' <<<"$out" | cut -d= -f2 | awk '{n+=$1} END{print n+0}') examples hold"
        grep -q '^CANNOT_RUN none' <<<"$out" || skip "$arm: UNMEASURABLE here: examples in $(sed -n 's/^CANNOT_RUN //p' <<<"$out")"
    else
        fail "$arm: $name (rc=$rc)" "$(grep FAIL <<<"$out")"
    fi
}
GUIDES=(README.md USER_GUIDE.md PROJECT_SETUP.md INSTALL.md SECURITY.md CONTRIBUTING.md CLAUDE-TEMPLATE.md docs/README.md
        docs/API_REFERENCE.md docs/ARCHITECTURE.md docs/SECURITY.md docs/SECURITY_GUIDE.md docs/GOVERNANCE-LIMITS.md
        docs/AI_POLYGLOT_GUIDANCE.md docs/behavioral-sequence-detection.md docs/language-tour.md
        docs/writing-rules-naab-reads.md docs/one-file-apps.md docs/polyglot/{nim,zig,julia,composition_patterns,optimization_guide,task_language_matrix}.md)
run_docs DE-01 "the book" docs/book/*.md
run_docs DE-02 "the guides" "${GUIDES[@]}"

OUT=$(facts links "${GUIDES[@]}" docs/book/*.md docs/index.html docs/governance.html vscode-naab/README.md) \
    && pass "DE-03: links resolve ($(tail -1 <<<"$OUT"))" || fail "DE-03: broken links" "$OUT"
printf '[x](nowhere.md)\n[y](right.md#no-such-heading)\n' > "$W/links.md"
OUT=$(facts links "$W/links.md"); [ "$(grep -c "links.md: " <<<"$OUT")" -eq 2 ] \
    && pass "DE-03c: control: a missing file and a missing heading are reported" || fail "DE-03c" "$OUT"

OUT=$(facts api "$NAAB" docs/API_REFERENCE.md) \
    && pass "DE-04: the reference lists every function ($(tail -1 <<<"$OUT"))" || fail "DE-04: API_REFERENCE.md and the binary differ" "$OUT"
mkdir -p "$W/r/docs" "$W/r/src/stdlib"
printf '## Module: json\n| `parse` | x |\n| `made_up` | x |\n' > "$W/r/docs/A.md"
printf 'bool JsonModule::hasFunction(const std::string& name) const {\n    return name == "parse" || name == "stringify";\n}\n' > "$W/r/src/stdlib/j.cpp"
OUT=$(facts api "$NAAB" "$W/r/docs/A.md")
grep -q "json.made_up is listed" <<<"$OUT" && grep -q "json.stringify exists and is not listed" <<<"$OUT" \
    && pass "DE-04c: control: a made-up and a missing function are reported" || fail "DE-04c" "$OUT"

cmp -s CLAUDE-TEMPLATE.md docs/CLAUDE-TEMPLATE.md && pass "DE-05: both copies of CLAUDE-TEMPLATE.md are the same" \
    || fail "DE-05: CLAUDE-TEMPLATE.md and docs/CLAUDE-TEMPLATE.md differ"

OUT=$(facts scores "$ROOT") && pass "DE-06: the language scores agree ($(tail -1 <<<"$OUT"))" || fail "DE-06: the language scores differ" "$OUT"
mkdir -p "$W/s/src/analyzer" "$W/s/docs/polyglot"
cp src/analyzer/language_scorer.cpp "$W/s/src/analyzer/"; cp docs/polyglot/task_language_matrix.md "$W/s/docs/polyglot/"
sed 's/"numerical_operations": {/"numerical_computation": {/' govern-template.json > "$W/s/govern-template.json"
OUT=$(facts scores "$W/s"); grep -q "never looks up" <<<"$OUT" && pass "DE-06c: control: a row nothing reads is reported" || fail "DE-06c" "$OUT"

echo ""
echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
