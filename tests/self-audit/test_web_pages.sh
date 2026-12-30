#!/bin/bash
# The web pages (docs/index.html, docs/governance.html) say what NAAb does.
#
#   WP-01  every setting the policy builder offers is in govern-template.json
#          (c: a made-up one is reported)
#   WP-02  every language, command-line flag and download the pages name exists, and
#          the front page counts the languages and modules right
#          (c: a made-up flag, a wrong count and a made-up download are reported)
#   WP-03  each govern.json shown on a page loads with no complaint
#          (c: a misspelled setting is reported)
#   WP-04  every program and command the front page shows does what the page says: the
#          six demos (exit code, and output line for line), the refusal taken apart, the
#          language samples, the koban (made, looked into, and refused when it tries to empty a
#          file; the README shows the same run), the first command, the install steps
#          (c: a changed word, a wrong exit code, an unmarked cut, a wrong sample, a changed
#          line of the koban's and a first command that fails in an empty folder are each
#          reported, and nothing else)
#   WP-05  in a browser: each preset of the builder, and the cleared form, writes a
#          govern.json that loads with no complaint; "Every check" writes them all
#   WP-06  the front page's chart is tools/protmap/baseline.json, cell for cell
#          (c: one changed cell is reported)
#   WP-07  in a browser: the front page draws all of it from its data with no script
#          error (c: a page whose data is damaged is reported)
#   WP-08  in a browser: the builder draws every section, each opens, and every button works
#          with no script error (c: a builder whose sections do not open is reported)
#   WP-09  the builder has the front page's colours and the same header and footer links
#          (c: a changed colour and a changed link are reported)
#   WP-10  in a browser, at window widths from 320 to 1440: the header's menu stays on one line
#          and no link runs over the next (c: a full menu shown in too narrow a window is reported)
#
# Kill table (observed 2026-12-23, one mistake planted in a page at a time):
#   a setting under a wrong name                 WP-01 (WP-05: its file does not load clean)
#   a language under a wrong name                WP-02
#   a flag no command reads                      WP-02
#   the builder writes a wrong key               WP-05
# WP-03, WP-04, WP-06 and WP-07 were written with the page of 2026-12-25, whose programs,
# policies and chart are data (#page-data); their controls plant the mistakes on every run.
# The first is one the page had: `naab-lang init && naab-lang main.naab`, and init makes
# no main.naab.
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
cp govern-template.json README.md "$W/bad/"; cp src/cli/*.cpp "$W/bad/src/cli/"
mkdir -p "$W/bad/tools/protmap" "$W/bad/.github/workflows"
cp tools/protmap/baseline.json "$W/bad/tools/protmap/"; cp .github/workflows/release.yml "$W/bad/.github/workflows/"
cp docs/protection-map.md docs/API_REFERENCE.md "$W/bad/docs/"
# Nine mistakes in the front page. PLANTED counts those whose text was there to change.
PLANTED=$(python3 -I - "$W/bad/docs/index.html" <<'PY'
import sys
page, n = open("docs/index.html", encoding="utf-8").read(), 0
for right, wrong in (
        ("would complete a dangerous 3-step pattern [HARD-MANDATORY]\",", "would complete a harmless 3-step pattern [HARD-MANDATORY]\","),
        ('"id": "honest",\n      "name": "Do honest work",\n      "bad": [],\n      "rc": 0', '"id": "honest",\n      "name": "Do honest work",\n      "bad": [],\n      "rc": 3'),
        ("Use a path under an allowed directory (e.g., ./data or ./output).\",\n        \"  ...\"", "Use a path under an allowed directory (e.g., ./data or ./output).\""),
        ("on the x-axis at 3\"", "on the x-axis at 4\""),
        (">naab-lang init</code>", ">naab-lang init &amp;&amp; naab-lang main.naab</code>"),
        ('"name": "Node", "l": ["cccc"', '"name": "Node", "l": ["ccco"'),
        ("naab-linux-x86_64.tar.gz", "naab-linux-x64.tar.gz"),
        ("14 polyglot languages", "15 polyglot languages"),
        ("Read notes.txt: 29 characters", "Read notes.txt: 31 characters")):
    i = page.find(right)
    if i >= 0:
        n, page = n + 1, page[:i] + wrong + page[i + len(right):]
open(sys.argv[1], "w", encoding="utf-8").write(page)
print(n)
PY
)
[ "$PLANTED" = 9 ] || fail "WP-00: only $PLANTED of 9 mistakes could be planted; the controls below mean nothing"
sed 's/code_quality\.no_pii/code_quality.no_such_check/; s/naab-lang init</naab-lang --no-such-flag init</
     s/--accent: #0b57d9;/--accent: #0b57da;/; s/index.html#limits/index.html#limit/' \
    docs/governance.html > "$W/bad/docs/governance.html"

OUT=$(facts page-table "$ROOT") && pass "WP-01: the builder's settings exist ($(tail -1 <<<"$OUT"))" || fail "WP-01" "$OUT"
OUT=$(facts page-table "$W/bad"); grep -q "no_such_check" <<<"$OUT" && pass "WP-01c: control: a made-up setting is reported" || fail "WP-01c" "$OUT"
OUT=$(facts page-lists "$ROOT" "$GOV") && pass "WP-02: the languages, flags and downloads exist, and the counts are right ($(tail -1 <<<"$OUT"))" || fail "WP-02" "$OUT"
OUT=$(facts page-lists "$W/bad" "$GOV"); [ "$(grep -c -e "--no-such-flag" -e "naab-linux-x64.tar.gz" -e "'15'" <<<"$OUT")" -eq 3 ] \
    && pass "WP-02c: control: a made-up flag, a made-up download and a wrong count are reported" || fail "WP-02c" "$OUT"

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

OUT=$(facts page-runs "$ROOT" "$NAAB") && pass "WP-04: the front page's programs and commands do what it says ($(tail -1 <<<"$OUT"))" || fail "WP-04" "$OUT"
OUT=$(facts page-runs "$W/bad" "$NAAB")
MISSED=""; for m in "leak: the refusal differs" "honest: the page shows exit 3" "rules: the page does not mark the cut" "sample match: it exits 0" "the first command, .* exits [1-9]" "koban: kobanRun differs" "koban: README.md does not show"; do
    grep -q "$m" <<<"$OUT" || MISSED+="not reported: $m"$'\n'
done
# One more line: with a changed word, the demo is also not the refusal taken apart below it.
N=$(grep -vc '^checked' <<<"$OUT")
[ -z "$MISSED" ] && [ "$N" -eq 8 ] && pass "WP-04c: control: six planted mistakes are reported, and nothing else" || fail "WP-04c: $N lines, 8 expected" "$MISSED$OUT"

OUT=$(facts page-map "$ROOT") && pass "WP-06: the chart is the measured baseline ($(tail -1 <<<"$OUT"))" || fail "WP-06" "$OUT"
OUT=$(facts page-map "$W/bad"); grep -q "node/exec as ccco" <<<"$OUT" && pass "WP-06c: control: one changed cell is reported" || fail "WP-06c" "$OUT"

OUT=$(facts page-look "$ROOT") && pass "WP-09: the builder looks like the front page and links to the same places ($(tail -1 <<<"$OUT"))" || fail "WP-09" "$OUT"
OUT=$(facts page-look "$W/bad"); grep -q "light colours" <<<"$OUT" && grep -q "headers link.*#limit'" <<<"$OUT" && ! grep -q "dark colours\|footers link" <<<"$OUT" \
    && pass "WP-09c: control: a changed colour and a changed link are reported" || fail "WP-09c" "$OUT"

CHROME=""
for c in /opt/pw-browsers/chromium google-chrome chromium chromium-browser; do
    command -v "$c" >/dev/null && { CHROME="$c"; break; }
done
# dom FILE -> the page as the browser leaves it
dom() { HOME="$W" timeout 60 "$CHROME" --headless --no-sandbox --disable-gpu --disable-background-networking --disable-component-update --host-resolver-rules='MAP * ~NOTFOUND' --user-data-dir="$W/profile" --dump-dom "file://$1" 2>/dev/null; }
# clicked PAGE COUNTS -> what the page holds after clicking every button in turn, and how many
# script errors it had. COUNTS is JavaScript; N(selector) counts elements.
clicked() {
    sed "s#<head>#<head><script>window.E=0;addEventListener('error',()=>E++);matchMedia=()=>({matches:true});</script>#
         s#</body>#<script>document.querySelectorAll('main button:not([data-copy],[id=btn-download])').forEach(b=>b.click());const N=s=>document.querySelectorAll(s).length;document.title='DRAWN '+$2+' errors='+E;</script></body>#" "$1" > "$W/clicked.html"
    dom "$W/clicked.html" | grep -o 'DRAWN [a-z0-9= ]*' | head -1
}
drawn() { clicked "$1" "'demos='+N('\#keys button')+' cells='+N('\#map .q-group i')+' files='+N('\#tree button')"; }
# One section starts open and is closed by its click; Clear and the presets come before the lists' Add buttons.
drawn_builder() { clicked "$1" "'missing='+(TABLE.sections.length+2-N('.rule'))+' closed='+N('.rule-body[hidden]')+' entries='+N('.entry')"; }
# header PAGE -> at how many widths the page was looked at, showed its full menu, and had a menu
# link that wraps or whose text is wider than its box (the boxes shrink, so the text runs over
# the next link), or a page wider than its window. The page is loaded once more in a frame, whose
# width is the window its styles go by.
header() {
    { cat "$1"; cat <<'JS'; } > "$W/header.html"
<script>
if (top === self) {
  const f = document.createElement("iframe");
  f.srcdoc = document.documentElement.outerHTML;
  f.onload = () => {
    const d = f.contentDocument, links = [...d.querySelectorAll(".nav-links a")];
    let widths = 0, full = 0, bad = 0;
    for (let w = 320; w <= 1440; w += 5) {
      f.style.cssText = `border:0;height:800px;width:${w}px`;
      const shown = links.filter(a => a.offsetParent);
      widths += f.contentWindow.innerWidth === w;
      full += shown.length > 1;
      bad += shown.some(a => a.offsetHeight > 30 || a.scrollWidth > a.clientWidth + 1) || d.documentElement.scrollWidth > w;
    }
    document.title = `HEADER widths=${widths} full=${full} bad=${bad}`;
  };
  document.body.append(f);
}
</script>
JS
    dom "$W/header.html" | grep -o 'HEADER widths=[0-9]* full=[0-9]* bad=[0-9]*' | head -1
}
# built PRESET -> the page's govern.json after a click on that preset
built() {
    sed "s#</body>#<script>document.querySelector('[data-preset=\"$1\"]').click(); document.title='CLICKED';</script></body>#" docs/governance.html > "$W/page.html"
    dom "$W/page.html" > "$W/dom.html"
    python3 -I - "$W/dom.html" <<'PY'
import html, re, sys
dom = open(sys.argv[1], encoding="utf-8", errors="replace").read()
m = re.search(r'id="json-output"[^>]*>(.*?)</(?:pre|code|div)>', dom, flags=re.S)
sys.exit(1) if "CLICKED" not in dom or not m else print(html.unescape(re.sub(r"<[^>]+>", "", m.group(1))))
PY
}
if [ -z "$CHROME" ]; then
    skip "WP-05, WP-07, WP-08, WP-10 UNMEASURABLE: no Chrome or Chromium here"
elif ! built "" > "$W/b_clear.json" || ! python3 -m json.tool < "$W/b_clear.json" >/dev/null; then
    skip "WP-05, WP-07, WP-08, WP-10 UNMEASURABLE: the browser did not render the page"
else
    for p in standard minimal security checks; do built "$p" > "$W/b_$p.json"; done
    for p in clear standard minimal security checks; do
        R=$(loads "$W/b_$p.json"); [ -z "$R" ] && pass "WP-05: the builder's $p file loads" || fail "WP-05: $p" "$R"
    done
    N=$(for p in clear standard minimal security checks; do md5sum < "$W/b_$p.json"; done | sort -u | wc -l)
    CHECKS=$(grep -co '"\(hard\|soft\|advisory\)"' "$W/b_checks.json")
    [ "$N" -eq 5 ] && [ "$CHECKS" -ge 30 ] && pass "WP-05c: control: five different files, $CHECKS checks in the last" \
        || fail "WP-05c: $N different files, $CHECKS checks"
    OUT=$(drawn docs/index.html)
    [ "$OUT" = "DRAWN demos=6 cells=323 files=5 errors=0" ] && pass "WP-07: the front page draws its demos, chart and files, and every button works" || fail "WP-07" "$OUT"
    sed 's/"scenes": \[/"scenes": [,/' docs/index.html > "$W/damaged.html"
    OUT=$(drawn "$W/damaged.html"); [[ "$OUT" == "DRAWN demos=0"*"errors="[1-9]* ]] && pass "WP-07c: control: a page with damaged data is reported" || fail "WP-07c" "$OUT"
    OUT=$(drawn_builder docs/governance.html)
    [ "$OUT" = "DRAWN missing=0 closed=1 entries=3 errors=0" ] && pass "WP-08: the builder draws every section, each opens, and every button works" || fail "WP-08" "$OUT"
    sed 's/box\.hidden = !box\.hidden/box.hidden = !bax.hidden/' docs/governance.html > "$W/stuck.html"
    OUT=$(drawn_builder "$W/stuck.html"); [[ "$OUT" == "DRAWN missing=0 closed="1[0-9]*"errors="[1-9]* ]] && pass "WP-08c: control: a builder whose sections do not open is reported" || fail "WP-08c" "$OUT"
    for page in index governance; do
        OUT=$(header "docs/$page.html")
        [[ "$OUT" == "HEADER widths=225 full="[1-9]*" bad=0" ]] && pass "WP-10: $page.html: the menu fits at every width (${OUT#HEADER })" || fail "WP-10: $page.html" "$OUT"
    done
    sed 's/@media (max-width: 1060px)/@media (max-width: 600px)/' docs/index.html > "$W/early.html"
    OUT=$(header "$W/early.html"); [[ "$OUT" == "HEADER widths=225 full="[1-9]*" bad="[1-9]* ]] && pass "WP-10c: control: a full menu in too narrow a window is reported (${OUT##* })" || fail "WP-10c" "$OUT"
fi

echo ""
echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
