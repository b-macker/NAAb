#!/usr/bin/env bash
# govern_diff_report.sh BASE HEAD NAAB_GOV OUT
#
# What a pull request's govern.json edits newly allow or refuse, for the
# Governance Check's PR comment (Bundle 22 PR 4). Report only: it never fails
# the job. For every govern.json and govern-template.json that changes between
# BASE and HEAD, `naab-gov diff` judges the BASE file against the HEAD file,
# each in a worktree of its own commit, so `extends` parents and relative paths
# resolve as they do for a project. Writes a Markdown section to OUT, or an
# empty OUT when no such file changed.
#
# Consumer: the reviewer and the review bot, who read the PR comment. Measured
# before wiring (observed, the last 60 PRs merged to master, 2026-12-11): 5
# changed a govern.json, 19 the template; on 5 of those 19 the report names
# settings a mid-run reload would refuse, 30 in all -- #365 set
# limits.data.string_length to 0 and switched requirements.error_handling off.
# It can over-alarm: keys removed on purpose because they enforced nothing
# (148d87ae) read as loosenings too, so it is a report, never a gate.
#
# The template `extends` an example ./base-govern.json that is not in the
# repository, so it does not load as written (exit 4 on all 38 versions,
# observed): it is judged with its `extends` key removed in both versions, and
# the report says so. docs/govern-template.json is a copy CI keeps identical
# (test_template_coverage.sh) and is not reported twice.
#
# Outcomes per file: "judged the same" (exit 0), "differs" (exit 1), and
# UNMEASURABLE -- a file that does not load (exit 4), or a naab-gov that printed
# no report (a broken probe never reads as "no difference").
set -uo pipefail

BASE="${1:?base}"; HEAD="${2:?head}"; GOV="${3:?naab-gov}"; OUT="${4:?out}"
: > "$OUT"
MAXLINES=80

if [ ! -x "$GOV" ]; then
    printf '### govern.json changes in this pull request\n\nUNMEASURABLE: naab-gov is not built here.\n' > "$OUT"
    exit 0
fi

files=$(git diff --name-only --no-renames "$BASE" "$HEAD" -- 2>/dev/null \
        | grep -E '(^|/)govern\.json$|^govern-template\.json$' || true)
[ -n "$files" ] || exit 0

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_govdiff_XXXXXX")
cleanup() {
    git worktree remove --force "$W/base" >/dev/null 2>&1 || true
    git worktree remove --force "$W/head" >/dev/null 2>&1 || true
    rm -rf "$W"
}
trap cleanup EXIT

{
    echo "### govern.json changes in this pull request"
    echo ""
    echo "What each edit newly allows or refuses, as \`naab-gov diff\` judges it (report only)."
    echo ""
} > "$OUT"

if ! git worktree add -q --detach "$W/base" "$BASE" >/dev/null 2>&1 \
   || ! git worktree add -q --detach "$W/head" "$HEAD" >/dev/null 2>&1; then
    echo "UNMEASURABLE: the base or head commit could not be checked out here." >> "$OUT"
    exit 0
fi

strip_extends() {  # FILE -> FILE.noext.json beside it, without "extends"
    python3 -I -c '
import json, sys
p = sys.argv[1]
d = json.load(open(p, encoding="utf-8"))
d.pop("extends", None)
json.dump(d, open(p[:-5] + ".noext.json", "w", encoding="utf-8"), indent=1)' "$1" 2>/dev/null
}

for f in $files; do
    # The PR chooses its paths and its govern.json's text, and both reach a
    # comment GitHub renders: a path holding "@" or a backtick could mention
    # someone or leave its code span, so only plain paths are named, and the
    # report's own backticks become quotes (it sits in a fenced block).
    if ! [[ "$f" =~ ^[A-Za-z0-9._/-]+$ ]]; then
        echo "- a govern.json whose path holds other characters: not reported" >> "$OUT"; continue
    fi
    b="$W/base/$f"; h="$W/head/$f"
    if [ ! -f "$b" ]; then echo "- \`$f\`: added (nothing to compare it with)" >> "$OUT"; continue; fi
    if [ ! -f "$h" ]; then echo "- \`$f\`: removed" >> "$OUT"; continue; fi
    note=""
    if [ "$f" = "govern-template.json" ]; then
        if strip_extends "$b" && strip_extends "$h"; then
            b="${b%.json}.noext.json"; h="${h%.json}.noext.json"
            note=" (judged without its example \`extends\`, which names a file the repository does not hold)"
        fi
    fi
    rep=$("$GOV" diff "$b" "$h" 2>/dev/null); rc=$?
    rep=${rep//"$W/base/"/}; rep=${rep//"$W/head/"/}
    rep=${rep//'`'/"'"}; rep=${rep//$'\r'/}
    case "$rc" in
        0|1)
            if ! grep -q '^Requests:' <<<"$rep"; then
                echo "- \`$f\`: UNMEASURABLE -- naab-gov diff printed no report (rc=$rc)$note" >> "$OUT"
                continue
            fi
            if [ "$rc" = 0 ]; then verdict="no request or setting is judged differently"; else verdict="differs"; fi
            {
                echo "<details><summary><code>$f</code>: $verdict$note</summary>"
                echo ""
                echo '```'
                head -n "$MAXLINES" <<<"$rep"
                [ "$(wc -l <<<"$rep")" -gt "$MAXLINES" ] && echo "... (cut at $MAXLINES lines)"
                echo '```'
                echo "</details>"
            } >> "$OUT" ;;
        *)
            echo "- \`$f\`: UNMEASURABLE -- the base or head version does not load (naab-gov diff exit $rc)$note" >> "$OUT" ;;
    esac
done
exit 0
