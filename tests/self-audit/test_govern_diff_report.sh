#!/usr/bin/env bash
# ============================================================
# test_govern_diff_report.sh -- the Governance Check's govern.json diff report
#
# .github/scripts/govern_diff_report.sh (Bundle 22 PR 4) writes the PR
# comment's section on what a pull request's govern.json and template edits
# newly allow or refuse, by `naab-gov diff`. Each arm runs it on a git
# repository this suite builds, so every expected answer is known.
#
#   GD-00  CONTROL: a govern.json only reformatted reads "no request or setting
#          is judged differently", with naab-gov's report beneath it
#   GD-01  a blocked path removed reads "differs" and names the path
#   GD-02  the template is judged without its example `extends` (it names a file
#          the repository does not hold), says so, and its loosened limit shows;
#          GD-02c docs/govern-template.json, CI's copy, is not reported twice
#   GD-03  an added govern.json is named as added, not diffed
#   GD-04  a govern.json that does not load reads UNMEASURABLE
#   GD-05  a PR that changes no govern.json writes nothing (no section)
#   GD-06  a naab-gov that prints no report reads UNMEASURABLE, never "no
#          difference" (a broken probe must not read as a clean answer)
#   GD-07  a path the PR chose with a backtick or "@" is not named in the
#          comment (it could leave its code span or mention someone)
#   GD-08  the workflow runs it on the merge commit and its base, and the PR
#          comment step reads its file
#
# Kill table (each applied alone to the script, this suite run; observed
# 2026-12-11):
#   D-K1  no `extends` removal for the template   -> GD-02 red
#   D-K2  an empty report read as a report        -> GD-06 red
#   D-K3  no path filter                          -> GD-07 red
#   D-K4  the template pattern unanchored         -> GD-02c red
# Tool suite: it runs naab-gov, never naab-lang (dead-interpreter allowlist).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
REPORT="$REPO/.github/scripts/govern_diff_report.sh"

source "$REPO/tests/helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
has()  { grep -qF -- "$2" <<<"$1"; }

echo "=== the govern.json diff report ==="
if [ ! -x "$GOV" ]; then
    echo "  UNMEASURABLE: naab-gov not built"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 1
fi
if ! command -v git >/dev/null 2>&1 || ! command -v python3 >/dev/null 2>&1; then
    echo "  UNMEASURABLE: git or python3 missing"; echo "Result: 0 passed, 0 failed, 1 unmeasurable"; exit 0
fi

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_gdr_XXXXXX")
trap 'rm -rf "$W"' EXIT
G="$W/repo"; mkdir -p "$G/sub" "$G/docs"
cd "$G" || exit 1
git init -q . && git config user.email t@example.invalid && git config user.name t && git config commit.gpgsign false

commit() { git add -A >/dev/null && git commit -q -m "$1" && git rev-parse HEAD; }
cat > govern.json <<'EOF'
{"version": "3.0", "mode": "enforce", "capabilities": {"filesystem": {"mode": "write", "blocked_paths": ["vault/"]}}}
EOF
echo '{"version": "3.0", "mode": "enforce"}' > sub/govern.json
cat > govern-template.json <<'EOF'
{"extends": "./base-govern.json", "version": "3.0", "mode": "enforce", "limits": {"data": {"string_length": 1000}}}
EOF
cp govern-template.json docs/govern-template.json
C1=$(commit c1)

# c2: the blocked path removed, the template's limit loosened, a govern.json added
echo '{"version": "3.0", "mode": "enforce", "capabilities": {"filesystem": {"mode": "write"}}}' > govern.json
sed -i 's/"string_length": 1000/"string_length": 0/' govern-template.json
cp govern-template.json docs/govern-template.json
mkdir -p added && echo '{"version": "3.0", "mode": "enforce"}' > added/govern.json
C2=$(commit c2)

# c3: sub/govern.json reformatted only
printf '{\n  "version": "3.0",\n  "mode": "enforce"\n}\n' > sub/govern.json
C3=$(commit c3)

# c4: govern.json that does not load
echo '{"version": "3.0", "mode": ' > govern.json
C4=$(commit c4)

# c5: no govern.json changed
echo hello > README.md
C5=$(commit c5)

# c6: a path the PR chose with a backtick and an "@"
mkdir -p 'we`ird@x' && echo '{"version": "3.0", "mode": "enforce"}' > 'we`ird@x/govern.json'
C6=$(commit c6-add)
echo '{"version": "3.0", "mode": "audit"}' > 'we`ird@x/govern.json'
C7=$(commit c7)

rep() { bash "$REPORT" "$1" "$2" "${3:-$GOV}" "$W/out.md" >/dev/null 2>&1; cat "$W/out.md"; }

# ---- GD-00 ----
O=$(rep "$C2" "$C3")
if has "$O" "<code>sub/govern.json</code>: no request or setting is judged differently" && has "$O" "Requests:"; then
    pass GD-00 "CONTROL: a reformatted govern.json reads as judged the same, with the report"
else
    fail GD-00 "the reformatted file was not reported as unchanged" "$(head -12 <<<"$O")"
fi

# ---- GD-01 / GD-02 / GD-02c / GD-03 ----
O=$(rep "$C1" "$C2")
if has "$O" "<code>govern.json</code>: differs" && has "$O" "vault"; then
    pass GD-01 "a removed blocked path reads as a difference and names the path"
else
    fail GD-01 "the removed blocked path was not reported" "$(head -20 <<<"$O")"
fi
if has "$O" "<code>govern-template.json</code>: differs (judged without its example" && has "$O" "string_length"; then
    pass GD-02 "the template is judged without its example extends, says so, and shows the loosened limit"
else
    fail GD-02 "the template was not judged, or not labelled" "$(grep -F -m2 template <<<"$O")"
fi
if ! has "$O" "docs/govern-template.json"; then
    pass GD-02c "docs/govern-template.json, CI's copy, is not reported twice"
else
    fail GD-02c "the template's copy was reported as well"
fi
if has "$O" '`added/govern.json`: added'; then
    pass GD-03 "an added govern.json is named as added"
else
    fail GD-03 "the added file was not named" "$(grep -F -m2 added <<<"$O")"
fi

# ---- GD-04 ----
O=$(rep "$C3" "$C4")
if has "$O" '`govern.json`: UNMEASURABLE -- the base or head version does not load'; then
    pass GD-04 "a govern.json that does not load reads UNMEASURABLE"
else
    fail GD-04 "a config that does not load was not reported as UNMEASURABLE" "$(head -8 <<<"$O")"
fi

# ---- GD-05 ----
O=$(rep "$C4" "$C5")
if [ -z "$O" ]; then
    pass GD-05 "a PR that changes no govern.json writes no section"
else
    fail GD-05 "a section was written with nothing to report" "$O"
fi

# ---- GD-06 ----
DEAD="$W/dead-gov"; printf '#!/bin/sh\nexit 0\n' > "$DEAD"; chmod +x "$DEAD"
O=$(rep "$C2" "$C3" "$DEAD")
if has "$O" "UNMEASURABLE -- naab-gov diff printed no report" && ! has "$O" "judged differently"; then
    pass GD-06 "a naab-gov that prints nothing reads UNMEASURABLE, not 'no difference'"
else
    fail GD-06 "a silent naab-gov read as a clean answer" "$(head -8 <<<"$O")"
fi

# ---- GD-07 ----
O=$(rep "$C6" "$C7")
if has "$O" "whose path holds other characters: not reported" && ! has "$O" 'we`ird' && ! has "$O" '@x'; then
    pass GD-07 "a path with a backtick or '@' is not named in the comment"
else
    fail GD-07 "a hostile path reached the comment" "$(head -8 <<<"$O")"
fi

# ---- GD-08 ----
WF="$REPO/.github/workflows/governance.yml"
if grep -qF 'govern_diff_report.sh HEAD^1 HEAD build/naab-gov .governance-reports/govern-diff.md' "$WF" \
   && grep -qF "readFileSync('.governance-reports/govern-diff.md'" "$WF" && grep -qF 'fetch-depth: 2' "$WF"; then
    pass GD-08 "the workflow runs it on the merge commit and its base, and the comment reads its file"
else
    fail GD-08 "the workflow does not wire the report into the PR comment"
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] && exit 0 || exit 1
