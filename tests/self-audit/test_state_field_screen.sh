#!/usr/bin/env bash
# ============================================================
# test_state_field_screen.sh — pin the A6 state-field screen as a baseline gate
#
# tools/screen_state_fields.py answers, for every DriftState/AgentTracker member:
# does anything WRITE it, and can the writer be REACHED? It found A6a
# (DriftState::pipeline_depth, never written, reported to scripts and to the
# chain-protected cdd_snapshot) and A6b (AgentTracker::lease_granted_turn,
# written 3x and read 0x).
#
# WHY THIS EXISTS AS A TEST. The tool shipped unregistered, and register B10 had
# just established the failure mode that creates: an unrun self-audit tool reads
# as coverage while providing none. Three of tests/gorilla's four source-text
# greps sat latent for exactly that reason. A screening pass nobody runs rots
# into a claim about the past.
#
# A6S-01  the tool's own self-test must pass (exit 0). That covers BOTH
#        directions: SELF_TEST_WRITTEN (known-written members must classify
#        written — the false-DEAD direction, which invented findings four times)
#        and SELF_TEST_UNWRITTEN (known-unwritten must classify unwritten — the
#        false-ALIVE direction, which HIDES them).
#
#        A194 (2026-12-13): the known-written loop skipped a member the parser
#        no longer found, so a struct read short passed its own control; it now
#        fails as the unwritten loop does. Its first run found one: a trailing
#        comment holding "(" made the parser read DriftState::instruction_history
#        as a function. The parser drops a trailing comment first; six members
#        entered, none flagged. Revert-checked: with the comment strip removed,
#        A6S-01 fails; with both changes removed, it passed while the member was
#        unscreened.
#
# A6S-02  the flagged set must match the pinned baseline exactly. A NEW unwritten
#        or unread field fails CI here instead of waiting to be found by
#        accident, which is what A6 observes has happened four times out of four.
#        Mirrors A2's inert_keys_baseline.txt.
#
# IDs are A6S-* rather than SF-*: tests/governance_v4/test_steering_efficacy.sh
# already prints SF-01..SF-04, and two suites emitting the same assertion id makes
# a suite log ambiguous to anything that greps by id — including the mutation
# harness pattern used elsewhere in this repo.
#
# A6S-03  the tool's output must be pure ASCII. Added after build-windows went
#        red on af1303a while every Linux job was green: the outcome column
#        carried an em dash, MSYS2's cp1252 stdout wrote it as byte 0x97, and
#        A6S-02's UTF-8 parser died reading it back -- reporting the empty
#        result as "flagged set drifted". Three separate defects in one line,
#        each now closed by its own control: the tool prints ASCII, the parser
#        reads with errors="replace", and PARSE_RC distinguishes a crashed
#        parser from a real drift. The assertion runs on every platform on
#        purpose; the one that breaks is not the one anyone runs before pushing.
#
# TWO PLATFORM BUGS LIVED IN THE REPORTING PATH, NOT THE CLASSIFICATION. Both
# reddened build-windows while A6S-01 passed there, which is the tell: the
# screen's ANSWER was right and the path from it to a reader was not. First the
# tool's stdout encoding (an em dash through cp1252, af1303a); then this
# parser's newline translation (print() emitting CRLF, bd3ae57) -- which
# compared unequal while printing IDENTICALLY, so the failure output itself was
# misleading. Hence: bytes out of the parser, CR stripped before comparing, and
# a `sed -n l` rendering on mismatch so control characters are visible.
#
# CHANGING THE BASELINE IS A DECISION, NOT A CHORE. A row leaving it means a
# field was populated or removed — update this file, SELF_TEST_UNWRITTEN and the
# A6 register row in the same change. A row entering it is a new finding and
# needs the empirical check with a positive control that A6 requires before
# anything is acted on.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
TOOL="$REPO/tools/screen_state_fields.py"
# Controls for the OUTPUT CHANNEL. Two platform bugs (below) lived in the path
# from a correct answer to this test's comparison, not in the answer. The class
# is generic, so the controls live in helpers and are exercised here as A6S-04.
. "$REPO/tests/helpers/encoding_controls.sh"
PASS=0; FAIL=0
ok()  { echo "  PASS [$1] $2"; PASS=$((PASS+1)); }
bad() { echo "  FAIL [$1] $2"; FAIL=$((FAIL+1)); }

if [ ! -f "$TOOL" ]; then
    echo "  FAIL [A6S-00] tools/screen_state_fields.py is missing"
    exit 1
fi

OUT="$(mktemp)"; trap 'rm -f "$OUT"' EXIT
# One invocation, reused by both assertions: the tool walks every source file
# twice per struct and takes ~1-2 minutes, so running it per-assertion would
# triple the suite's slowest test for no added coverage.
timeout 600 python3 "$TOOL" > "$OUT" 2>&1
TOOL_RC=$?

# --- A6S-01: the instrument's own controls, both directions ---
if [ "$TOOL_RC" -eq 0 ] && grep -q '^self-test failures: 0' "$OUT"; then
    ok "A6S-01" "screening tool self-test passes (both directions)"
else
    bad "A6S-01" "tool exited $TOOL_RC / self-test not clean"
    grep -E '^!! SELF-TEST FAIL' "$OUT" | sed 's/^/       /'
fi

# --- A6S-02: flagged set matches the pinned baseline ---
# Baseline as of 2026-09-06, from a 134-member screen (DriftState 112,
# AgentTracker 22). Both entries are registered as A6a/A6b and deliberately
# NOT fixed — populating pipeline_depth changes chain-protected evidence and
# needs the same call A4 and the A2 keys are waiting on.
EXPECTED="DriftState.pipeline_depth NEVER-WRITTEN
AgentTracker.lease_granted_turn WRITTEN-NEVER-READ"

ACTUAL="$(python3 - "$OUT" <<'PY'
import re, sys
struct, rows = None, []
# errors="replace": a stray byte must never be able to masquerade as drift.
# This exact parse died on build-windows (af1303a) with UnicodeDecodeError on
# byte 0x97 -- the tool's em dash, written through cp1252 -- and the empty
# result was reported as "flagged set drifted from the pinned baseline". The
# tool now emits ASCII (A6S-03 enforces it); this handle is the second line of
# defence, and PARSE_RC below is what keeps a crash from reading as a result.
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    m = re.match(r'^(DriftState|AgentTracker)\s+\(', line)
    if m:
        struct = m.group(1); continue
    m = re.match(r'^([a-z_]\w*)\s+\d+\s+\d+\s+(NEVER WRITTEN|WRITTEN, NEVER READ|NO ACCESS)', line)
    if m and struct:
        kind = {"NEVER WRITTEN": "NEVER-WRITTEN",
                "WRITTEN, NEVER READ": "WRITTEN-NEVER-READ",
                "NO ACCESS": "NO-ACCESS"}[m.group(2)]
        rows.append(f"{struct}.{m.group(1)} {kind}")
# Write BYTES, not text. print() goes through a text wrapper that translates
# "\n" to "\r\n" on Windows, and command substitution strips only the trailing
# newline -- so ACTUAL came back carrying CRs, compared unequal to EXPECTED, and
# both sides printed IDENTICALLY in the failure output. That is what reddened
# build-windows on bd3ae57, one commit after the encoding fix. Reproduce on
# Linux by inserting sys.stdout.reconfigure(newline="\r\n") above.
sys.stdout.buffer.write(("\n".join(rows) + "\n").encode("utf-8"))
PY
)"
PARSE_RC=$?
# Second line of defence: normalise line endings before comparing. The source
# fix above is the real one; this keeps any future CR from a different origin
# (a tool rewrite, a shell wrapper) from reading as drift.
ACTUAL="$(printf '%s' "$ACTUAL" | enc_strip_cr)"

if [ "$PARSE_RC" -ne 0 ]; then
    bad "A6S-02" "the baseline PARSER failed (exit $PARSE_RC) -- this is NOT a drift result"
    echo "       Empty output is not a negative result. Fix the parser, then re-run."
elif [ "$ACTUAL" = "$EXPECTED" ]; then
    ok "A6S-02" "flagged set matches baseline (2 entries: A6a, A6b)"
else
    bad "A6S-02" "flagged set drifted from the pinned baseline"
    echo "       --- expected ---"; echo "$EXPECTED" | sed 's/^/       /'
    echo "       --- actual ---";   echo "${ACTUAL:-<none parsed>}" | sed 's/^/       /'
    # Escaped form, because the plain rendering above is not always enough to
    # SEE the difference: on bd3ae57 the two lists printed identically and the
    # mismatch was invisible CRs. `sed -n l` shows control characters and marks
    # end-of-line with $, so a whitespace-only difference is legible at a glance
    # instead of looking like the assertion is lying.
    if [ -n "$ACTUAL" ]; then
        enc_escaped_diff expected "$EXPECTED" actual "$ACTUAL" | sed 's/^/       /'
    fi
    echo "       A row LEAVING means a field was populated or removed: update this"
    echo "       baseline, SELF_TEST_UNWRITTEN and the A6 register row together."
    echo "       A row ENTERING is a new finding: it needs an empirical check with a"
    echo "       positive control before anything is acted on (A6's constraint)."
fi

# --- A6S-03: the tool's output must be pure ASCII ---
# Not cosmetic, and not a Windows-only concern once asserted here. Python
# encodes stdout with the LOCALE's encoding: cp1252 under MSYS2 silently writes
# an em dash as byte 0x97 and the reader above dies on it; a bare C locale
# raises UnicodeEncodeError in the tool instead. One character in the outcome
# column reddened build-windows on af1303a while every Linux job stayed green,
# so this assertion exists to fail on the Linux runner too -- the platform that
# breaks is not the platform anyone runs before pushing.
if OFFENDERS="$(enc_has_non_ascii "$OUT")"; then
    bad "A6S-03" "tool printed non-ASCII bytes (breaks cp1252/C-locale round-trip)"
    echo "$OFFENDERS" | sed 's/^/       /'
else
    ok "A6S-03" "tool output is ASCII-only (portable across stdout encodings)"
fi

# --- A6S-04: the output-channel controls must themselves work ---
# A helper nobody exercises is register B10's failure: it reads as coverage
# while providing none. This runs the helper's own positive AND negative
# controls (the ASCII check must fire on 0x97 and on U+2014, and must NOT fire
# on pure ASCII or on a CR; the CRLF fixture must compare unequal before
# normalising and equal after; the escaped renderer must actually surface the
# CR). Each of the four was mutation-tested: breaking any one fails this.
if enc_self_test > "$OUT.enc" 2>&1; then
    ok "A6S-04" "output-channel controls pass their own self-test"
else
    bad "A6S-04" "tests/helpers/encoding_controls.sh self-test FAILED"
    sed 's/^/       /' "$OUT.enc"
fi
rm -f "$OUT.enc"

echo ""
echo "state-field screen: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
