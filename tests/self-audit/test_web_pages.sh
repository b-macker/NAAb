#!/bin/bash
# The web pages (docs/index.html, docs/governance.html) say what NAAb does.
#
#   WP-01  every setting the policy builder offers is in govern-template.json
#          (c: a made-up one is reported)
#   WP-02  every language and command-line flag the pages name exists
#          (c: a made-up flag is reported)
#   WP-03  each govern.json shown on a page loads with no complaint
#          (c: a misspelled setting is reported)
#   WP-04  the front page's two programs print what the page shows
#          (c: the refused one runs without its rule)
#   WP-05  in a browser: each preset of the builder, and the cleared form, writes a
#          govern.json that loads with no complaint; "Every check" writes them all
#
# Kill table (observed 2026-12-23, one mistake planted in a page at a time):
#   a setting under a wrong name                 WP-01 (WP-05: its file does not load clean)
#   a language under a wrong name                WP-02
#   a flag no command reads                      WP-02
#   a misspelled setting in a shown govern.json  WP-03
#   a changed word in the refusal shown          WP-04
#   a changed number in the output shown         WP-04p
#   the builder writes a wrong key               WP-05
# Its first run found two: a setting that does nothing in a shown govern.json, and a
# refusal shown without the At: and Why: lines it has today.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$ROOT/build/naab-lang}"; GOV="${NAAB_GOV:-$ROOT/build/naab-gov}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1"; [ -n "${2:-}" ] && head -12 <<<"$2" | sed 's/^/        /' | cut -c1-240; FAIL=$((FAIL+1)); }
skip() { echo "  SKIP: $1"; SKIP=$((SKIP+1)); }
echo "=== The web pages say what NAAb does ==="
[ -x "$NAAB" ] && [ -x "$GOV" ] || { echo "  FAIL: naab-lang or naab-gov not built"; exit 1; }
if [ -n "${WINDIR:-}" ]; then
    skip "UNMEASURABLE on Windows: the pages are the same files everywhere, and Linux checks them"
    echo "  Results: 0 passed, 0 failed, 1 skipped"; exit 0
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_web_XXXXXX")"
trap 'rm -rf "$W"' EXIT
cd "$ROOT" || exit 1
facts() { python3 "$SCRIPT_DIR/doc_facts.py" "$@" 2>&1; }
mkdir -p "$W/bad/docs" "$W/bad/src/cli"
cp docs/index.html "$W/bad/docs/"; cp govern-template.json "$W/bad/"; cp src/cli/*.cpp "$W/bad/src/cli/"
sed 's/code_quality\.no_pii/code_quality.no_such_check/; s/naab-lang init</naab-lang --no-such-flag init</' \
    docs/governance.html > "$W/bad/docs/governance.html"

OUT=$(facts page-table "$ROOT") && pass "WP-01: the builder's settings exist ($(tail -1 <<<"$OUT"))" || fail "WP-01" "$OUT"
OUT=$(facts page-table "$W/bad"); grep -q "no_such_check" <<<"$OUT" && pass "WP-01c: control: a made-up setting is reported" || fail "WP-01c" "$OUT"
OUT=$(facts page-lists "$ROOT" "$GOV") && pass "WP-02: the languages and flags exist ($(tail -1 <<<"$OUT"))" || fail "WP-02" "$OUT"
OUT=$(facts page-lists "$W/bad" "$GOV"); grep -q -- "--no-such-flag" <<<"$OUT" && pass "WP-02c: control: a made-up flag is reported" || fail "WP-02c" "$OUT"

# loads FILE: empty when a program runs under it with no complaint about its settings
printf 'main {\n    print("RAN")\n}\n' > "$W/p.naab"
loads() {
    local d; d=$(mktemp -d "$W/cfg_XXXXXX")
    cp "$1" "$d/govern.json"; cp "$W/p.naab" "$d/"
    local out rc; out=$(cd "$d" && AUDIT_KEY=k TELEMETRY_KEY=k NAAB_KEY=k GEMINI_API_KEY=k timeout 60 "$NAAB" p.naab --lint-only 2>&1 </dev/null); rc=$?
    [ "$rc" -eq 0 ] && grep -q '\[governance\] Loaded' <<<"$out" || echo "rc=$rc $(grep -m2 -i error <<<"$out")"
    grep -i 'warning\|unknown\|not read\|no effect\|enforces nothing' <<<"$out"
}
for page in index governance; do
    mkdir "$W/$page"; facts page-json "docs/$page.html" "$W/$page" >/dev/null
    BAD=""; N=0
    for f in "$W/$page"/*.json; do [ -e "$f" ] || break; N=$((N+1)); R=$(loads "$f"); [ -n "$R" ] && BAD+="$(basename "$f"): $R"$'\n'; done
    [ "$N" -gt 0 ] && [ -z "$BAD" ] && pass "WP-03: $page.html: its $N configurations load" || fail "WP-03: $page.html ($N found)" "$BAD"
done
printf '{"version": "5.0", "mode": "enforce", "code_quality": {"no_secret": {"level": "hard"}}}' > "$W/typo.json"
[ -n "$(loads "$W/typo.json")" ] && pass "WP-03c: control: a misspelled setting is reported" || fail "WP-03c: loads() reports nothing"

# The front page: <pre> 0 is the rule, 1 the refusal; 2 a program, 3 what it prints.
python3 -I - "$W" <<'PY'
import html, re, sys
blocks = re.findall(r"<pre[^>]*>(.*?)</pre>", open("docs/index.html", encoding="utf-8").read(), flags=re.S)
for i, b in enumerate(blocks):
    open(f"{sys.argv[1]}/pre{i}", "w", encoding="utf-8").write(html.unescape(re.sub(r"<[^>]+>", "", b)))
PY
squash() { tr -s ' \n' ' ' <<<"$1"; }
ERR=$(squash "$(sed -n '/^Error/,/operation was blocked/p' "$W/pre1")")
mkdir "$W/quick"; cp examples/quickstart/agent_task.naab examples/quickstart/govern.json "$W/quick/"  # a first run: a repeat shows less
OUT=$(cd "$W/quick" && GEMINI_API_KEY=placeholder timeout 60 "$NAAB" agent_task.naab 2>&1 </dev/null); RC=$?
SHOWN="${ERR//behavioral_sequences ./behavioral_sequences.}"; SHOWN="${SHOWN% }"
if [ "$RC" -eq 3 ] && [ ${#SHOWN} -gt 200 ] && [[ "$(squash "$OUT")" == *"$SHOWN"* ]]; then pass "WP-04: the refusal shown is the refusal given"
else fail "WP-04: the refusal differs (rc=$RC)" "page: $SHOWN"$'\n'"run:  $(squash "$OUT")"; fi
mkdir "$W/noseq"; cp examples/quickstart/agent_task.naab "$W/noseq/"
sed 's/"enabled": true/"enabled": false/' examples/quickstart/govern.json > "$W/noseq/govern.json"
sed -i 's/agent.send(h, encoded)/"not sent"/' "$W/noseq/agent_task.naab"
OUT=$(cd "$W/noseq" && GEMINI_API_KEY=placeholder timeout 60 "$NAAB" agent_task.naab 2>&1 </dev/null)
grep -q '^sent: not sent' <<<"$OUT" && pass "WP-04c: control: without the rule and the send, it runs" || fail "WP-04c" "$OUT"
mkdir "$W/two"; cp "$W/pre2" "$W/two/app.naab"
WANT=$(tail -n +2 "$W/pre3")
OUT=$(cd "$W/two" && timeout 60 "$NAAB" app.naab --no-governance 2>/dev/null </dev/null)
if grep -qi "python support not available" <<<"$OUT"; then skip "WP-04p UNMEASURABLE: no embedded Python in this build"
elif [ -n "$WANT" ] && [ "$OUT" = "$WANT" ]; then pass "WP-04p: the three-language program prints what the page shows"
else fail "WP-04p" "page: $WANT"$'\n'"run:  $OUT"; fi

CHROME=""
for c in /opt/pw-browsers/chromium google-chrome chromium chromium-browser; do
    command -v "$c" >/dev/null && { CHROME="$c"; break; }
done
# built PRESET -> the page's govern.json after a click on that preset
built() {
    sed "s#</body>#<script>document.querySelector('[data-preset=\"$1\"]').click(); document.title='CLICKED';</script></body>#" docs/governance.html > "$W/page.html"
    HOME="$W" timeout 60 "$CHROME" --headless --no-sandbox --disable-gpu --disable-background-networking --disable-component-update --host-resolver-rules='MAP * ~NOTFOUND' --user-data-dir="$W/profile" --dump-dom "file://$W/page.html" 2>/dev/null > "$W/dom.html"
    python3 -I - "$W/dom.html" <<'PY'
import html, re, sys
dom = open(sys.argv[1], encoding="utf-8", errors="replace").read()
m = re.search(r'id="json-output"[^>]*>(.*?)</(?:pre|code|div)>', dom, flags=re.S)
sys.exit(1) if "CLICKED" not in dom or not m else print(html.unescape(re.sub(r"<[^>]+>", "", m.group(1))))
PY
}
if [ -z "$CHROME" ]; then
    skip "WP-05 UNMEASURABLE: no Chrome or Chromium here"
elif ! built "" > "$W/b_clear.json" || ! python3 -m json.tool < "$W/b_clear.json" >/dev/null; then
    skip "WP-05 UNMEASURABLE: the browser did not render the page"
else
    for p in standard minimal security checks; do built "$p" > "$W/b_$p.json"; done
    for p in clear standard minimal security checks; do
        R=$(loads "$W/b_$p.json"); [ -z "$R" ] && pass "WP-05: the builder's $p file loads" || fail "WP-05: $p" "$R"
    done
    N=$(for p in clear standard minimal security checks; do md5sum < "$W/b_$p.json"; done | sort -u | wc -l)
    CHECKS=$(grep -co '"\(hard\|soft\|advisory\)"' "$W/b_checks.json")
    [ "$N" -eq 5 ] && [ "$CHECKS" -ge 30 ] && pass "WP-05c: control: five different files, $CHECKS checks in the last" \
        || fail "WP-05c: $N different files, $CHECKS checks"
fi

echo ""
echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
