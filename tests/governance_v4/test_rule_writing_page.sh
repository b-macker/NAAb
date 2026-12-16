#!/usr/bin/env bash
# ============================================================
# test_rule_writing_page.sh -- every example on docs/writing-rules-naab-reads.md
# behaves as the page says (A318 (d))
#
# The page tells an instruction file's author which lines NAAb turns into
# rules. Its examples table (between the pinned-examples markers) is read by
# this suite, and each line is put alone in a scratch project's CLAUDE.md and
# asked of `naab-gov context file:CLAUDE.md --json`: what it became, its
# status, and the setting naab-gov context points to. A page claim the reader
# does not bear out fails here.
#
#   WP-00  CONTROL: the table is found and has rows of every kind the page
#          names (a broken parse reads "0 rows", never a pass)
#   WP-01  every example behaves as its row says
#   WP-02  CONTROL: the same checker, given a row with a wrong expectation,
#          reports it (the checker can fail)
#
# Binary: NAAB_GOV, else build/naab-gov.
#
# Kill table (each mutant applied alone, naab-gov rebuilt, this suite run;
# observed 2026-12-16 on the default build; WP-02 reads red with any engine
# mutant too, because it wants exactly one mismatch):
#   W1  scopedClause() always false                 -> WP-01 (WP-02)
#   W2  codeShapedName() admits every name          -> WP-01 (WP-02)
#   W3  hintFor() returns no hint                   -> WP-01 (WP-02)
#   W4  the checker compares nothing (harness)      -> WP-02
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
PAGE="${WP_PAGE:-$REPO/docs/writing-rules-naab-reads.md}"
[ -x "$GOV" ] || { echo "naab-gov not built -- UNMEASURABLE, not a pass"; exit 1; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store   # unsigned configs

T="$(mktemp -d "${TMPDIR:-/tmp}/naab_wpage_XXXXXX")"
trap 'rm -rf "$T"' EXIT
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }

echo "=== the rule-writing page's examples ==="

# check PAGE -> one line per row: OK|BAD <line> -- <why>; a last line "ROWS n KINDS k"
check() {
    python3 -I - "$1" "$GOV" "$T" <<'PY'
import json, os, subprocess, sys
page, gov, tmp = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(page, "rb").read().decode("utf-8")
a, b = text.find("<!-- pinned-examples:start -->"), text.find("<!-- pinned-examples:end -->")
rows = []
if 0 <= a < b:
    for ln in text[a:b].splitlines():
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) != 4 or not cells[0].startswith("`` ") or not cells[0].endswith(" ``"):
            continue
        rows.append((cells[0][3:-3], cells[1], cells[2], cells[3]))
def became(xs):
    if not xs:
        return "not listed", "-"
    x = xs[0]
    c, m = x["category"], x.get("maps_to", "")
    kind = {"requirement": "listed", "style": "style"}.get(c)
    if c == "banned":
        kind = "ban import" if "banned_imports" in m else "ban"
    elif c == "language":
        kind = "block language" if m == "languages.blocked" else "preference"
    return kind or c, x.get("enforcement", "-")
kinds = set()
for i, (line, want_kind, want_status, want_point) in enumerate(rows):
    kinds.add(want_kind)
    d = os.path.join(tmp, "row%d" % i)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "CLAUDE.md"), "w", encoding="utf-8").write("# Rules\n- " + line + "\n")
    json.dump({"version": "5.0", "mode": "enforce", "project_context": {"enabled": True}},
              open(os.path.join(d, "govern.json"), "w"))
    r = subprocess.run([gov, "context", "file:CLAUDE.md", "--json"], cwd=d, stdin=subprocess.DEVNULL,
                       capture_output=True, timeout=120)
    try:
        xs = json.loads(r.stdout)["project_context"]["extractions"]
    except Exception:
        print("BAD %s -- naab-gov context gave no report (exit %d)" % (line, r.returncode))
        continue
    kind, status = became(xs)
    q = xs[0].get("questions", {}) if xs else {}
    point = (q.get("hint") or {}).get("setting") or (q.get("proposal") or {}).get("setting") or "-"
    got = (kind, status, point)
    want = (want_kind, want_status, want_point)
    print(("OK %s" if got == want else "BAD %s -- got %s, the page says %s") % ((line,) if got == want else (line, got, want)))
print("ROWS %d KINDS %d" % (len(rows), len(kinds)))
PY
}

OUT="$(check "$PAGE" 2>&1)"
rows="$(sed -n 's/^ROWS \([0-9]*\) KINDS \([0-9]*\)$/\1 \2/p' <<<"$OUT")"
read -r nrows nkinds <<<"${rows:-0 0}"
if [ "${nrows:-0}" -ge 20 ] && [ "${nkinds:-0}" -ge 7 ]; then
    pass WP-00 "CONTROL: the examples table was read ($nrows rows, $nkinds kinds)"
else
    fail WP-00 "the examples table was not read" "rows=$nrows kinds=$nkinds; $(head -3 <<<"$OUT" | tr '\n' ' ')"
fi
bad="$(grep -c '^BAD ' <<<"$OUT")"
ok="$(grep -c '^OK ' <<<"$OUT")"
if [ "$bad" = 0 ] && [ "$ok" = "${nrows:-x}" ]; then
    pass WP-01 "every example ($ok) behaves as the page says"
else
    fail WP-01 "$bad example(s) do not behave as the page says" "$(grep '^BAD ' <<<"$OUT" | head -5 | tr '\n' ' ')"
fi
# WP-02: the same checker on a copy of the page with one row's expectation
# changed must report exactly that row
sed 's/^| `` Never use ruby `` | block language | partial | - |$/| `` Never use ruby `` | ban | partial | - |/' "$PAGE" > "$T/planted.md"
if cmp -s "$PAGE" "$T/planted.md"; then
    fail WP-02 "the planted row was not found on the page"
else
    P="$(check "$T/planted.md" 2>&1)"
    if [ "$(grep -c '^BAD ' <<<"$P")" = 1 ] && grep -q '^BAD Never use ruby -- ' <<<"$P"; then
        pass WP-02 "CONTROL: a row with a wrong expectation is reported (the checker can fail)"
    else
        fail WP-02 "the checker missed a planted mismatch" "$(grep -c '^BAD ' <<<"$P") BAD lines"
    fi
fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
