#!/usr/bin/env bash
# ============================================================
# test_path_policy_reach.sh -- does the path policy cover the program?
#
# WHY THIS EXISTS. capabilities.filesystem.allowed_paths / blocked_paths are
# enforced by checkPathAccess(), which NAAb's standard library calls. A polyglot
# block reaches the filesystem through its own language runtime and never passes
# through it. Measured on fb1e4bd: file.read() on a blocked path is a HARD block
# while a <<python>> block in the SAME program reads that file and governance
# reports PASS.
#
# Nothing in govern.json says so. The file reads as though the rules cover the
# program, and that is the defect CONTRA-013 addresses -- by reporting the
# boundary, not by moving it.
#
# WHAT THIS SUITE IS FOR, and it is not "does a string appear". An advisory is
# worth shipping only if its claim is TRUE and its remedy WORKS, so:
#
#   PR-01..04  the advisory fires where the bypass is reachable
#   PR-05..06  controls: it stays silent where it would be false
#   PR-07      the CLAIM is true where it is made: without Linux Landlock a
#              SUBPROCESS language (shell) reads the blocked path; under
#              Landlock (Bundle 24 PR 3) the read is refused and the block ran
#   PR-07n     PINNED: the same program under tools/oscage/no_landlock.py
#              reads it -- PR-07's matched control
#   PR-07b     the claim's carve-out is true too -- embedded Python is held,
#              because its audit hook asks the same path decision file.read()
#              does (test_python_path_policy.sh is the full suite for that)
#   PR-08      the positive control for PR-07: the same path IS blocked for
#              NAAb code, so PR-07 is measuring the boundary and not a config
#              that permits everything
#   PR-09      the REMEDY works -- "restricted" really refuses polyglot
#   PR-10      it is ADVISORY: the run still exits 0
#
# Without PR-07 and PR-09 this suite would certify a warning that reads well and
# might be wrong in either direction. Without PR-08, PR-07 passes on a build
# where blocked_paths does nothing at all.
#
# WHY "standard" IS IN THE FIRING SET. The #222 registry gate refuses every
# language at "restricted". SubprocessContainment blocks fork and exec at
# "standard", which stops shell/ruby/node -- but PHP was measured reading a
# blocked path at "standard" (its executor escapes containment there), so the
# default enforce posture still leaks. It used to be the embedded Python executor
# that leaked at "standard"; its audit hook now consults the path policy, which
# is why PR-07 uses shell (at "elevated", where fork is allowed) and PR-07b pins
# that Python is held.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; SKIP=0
LAST_OUTPUT=""
ok()   { echo "  PASS [$1] $2"; PASS=$((PASS+1)); }
bad()  {
    echo "  FAIL [$1] $2"
    [ -n "${LAST_OUTPUT:-}" ] && echo "$LAST_OUTPUT" | sed 's/^/        | /' | head -12
    FAIL=$((FAIL+1))
}
skip() { echo "  SKIP [$1] $2"; SKIP=$((SKIP+1)); }
report() { echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"; }

echo "=== Path policy reach (CONTRA-013) ==="

if [ ! -x "$NAAB" ]; then
    skip "PR-00" "naab-lang not built -- UNMEASURABLE, not a pass"; report; exit 0
fi

# Unsigned govern.json in every fixture; with a real trust store present each
# run is an INTEGRITY BLOCK before any of this is consulted, and every "silent"
# assertion would pass for the wrong reason.
source "$REPO/tests/helpers/trust_setup.sh"
setup_isolated_trust

W="$(mktemp -d)"
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT
# The target sits in $W, and every reference to it below is RELATIVE, because
# the program, the polyglot block and the config all resolve against the same
# working directory. An absolute path here would be in the SHELL's vocabulary:
# under MSYS2 `mktemp -d` yields /tmp/xxx, the embedded Python is a native
# Windows build, and it answered this fixture with
# "FileNotFoundError: /tmp/tmp.../secret.txt". PR-07 then read as "the block ran
# but did not read the blocked path", i.e. as evidence that CONTRA-013 had
# become false, when the truth was that the fixture could not reach the file.
echo "POLICY_REACH_SECRET" > "$W/secret.txt"

# $1 = sandbox_level ("" leaves the key out entirely, which enforce mode
#      resolves to "standard" -- a distinct condition from setting it)
# $2 = filesystem body fragment
cfg() {
    local lvl_json=""
    [ -n "$1" ] && lvl_json="\"sandbox_level\": \"$1\""
    cat > "$W/govern.json" <<EOF
{
  "version": "4.0",
  "meta": { "mode": "enforce" },
  "security": { $lvl_json },
  "capabilities": {
    "filesystem": { "mode": "readwrite", $2 },
    "shell": { "enabled": true }
  }
}
EOF
    if command -v python3 >/dev/null 2>&1; then
        python3 -c "import json,sys; json.load(sys.stdin)" < "$W/govern.json" 2>/dev/null \
            || bad "PR-CFG" "generated govern.json is not valid JSON -- fixture is broken"
    fi
}

# Runs a trivial program and reports whether CONTRA-013 was raised.
advisory() {
    printf 'main {\n  print("ran")\n}\n' > "$W/p.naab"
    LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" p.naab) 2>&1 )
    case "$LAST_OUTPUT" in
        *CONTRA-013*) echo "fires" ;;
        *)            echo "silent" ;;
    esac
}

# --- PR-01..04: fires wherever the bypass is reachable --------------------
for spec in \
    "standard|\"blocked_paths\": [\"./secret.txt\"]|PR-01|a blocked path at \"standard\"" \
    "elevated|\"blocked_paths\": [\"./secret.txt\"]|PR-02|a blocked path at \"elevated\"" \
    "elevated|\"allowed_paths\": [\"./data\"]|PR-03|an allowlist at \"elevated\"" \
    "|\"blocked_paths\": [\"./secret.txt\"]|PR-04|an unset level (enforce resolves it to \"standard\")"
do
    IFS='|' read -r lvl body id desc <<< "$spec"
    cfg "$lvl" "$body"
    R=$(advisory)
    if [ "$R" = "fires" ]; then ok "$id" "reported for $desc"
    else bad "$id" "no CONTRA-013 for $desc"; fi
done

# --- PR-05/06: controls -- silent where the claim would be false ----------
cfg "restricted" "\"blocked_paths\": [\"./secret.txt\"]"
R=$(advisory)
if [ "$R" = "silent" ]; then
    ok "PR-05" "silent at \"restricted\", where polyglot is refused (control)"
else
    bad "PR-05" "fired at \"restricted\" -- the advisory would be false there"
fi

cfg "elevated" "\"allowed_paths\": [], \"blocked_paths\": []"
R=$(advisory)
if [ "$R" = "silent" ]; then
    ok "PR-06" "silent with no path policy at all (control)"
else
    bad "PR-06" "fired without a path policy -- nothing to warn about"
fi

# --- PR-07: the claim is true where it is made ----------------------------
# Bundle 24 PR 3: where Linux Landlock exists, naab-lang confines a separate-
# process block to the path policy, so the read is refused there and the leak
# holds only without Landlock. So the arm is measured on both sides (as
# test_env_file_bypass.sh's sh_limit/sh_landlock are): PR-07 under Landlock,
# the read refused; PR-07n under tools/oscage/no_landlock.py, the leak pinned.
# Each needs the block's own marker in its VALUE (a polyglot block's stdout as
# a statement is captured, not forwarded), so a block that never ran is
# UNMEASURABLE, not a refusal. Before this, PR-07's block wrote a new file in
# the project root, which Landlock refuses (decision 3), the program stopped,
# and the arm read SKIP on a build where the claim had become false -- a
# silent skip, found by screening the suites that pin CONTRA-013's limit.
source "$REPO/tests/helpers/landlock.sh"
cfg "elevated" "\"blocked_paths\": [\"./secret.txt\"]"
cat > "$W/bypass.naab" <<'EOF'
main {
  let r = <<sh
echo "RAN-""pr07"
cat secret.txt 2>/dev/null
true
>>
  print(r)
}
EOF
pr07_leaked() { grep -q POLICY_REACH_SECRET <<<"$LAST_OUTPUT"; }
pr07_ran()    { grep -q 'RAN-pr07' <<<"$LAST_OUTPUT"; }
if [ -z "$(ll_abi "$NAAB")" ]; then
    LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" bypass.naab) 2>&1 )
    if pr07_leaked; then
        ok "PR-07" "no Landlock here: the advisory tells the truth, a <<sh>> block read a blocked path"
    elif ! pr07_ran; then
        skip "PR-07" "the shell block did not execute here -- UNMEASURABLE, not a pass"
    else
        bad "PR-07" "no Landlock, the block ran but did not read the blocked path -- CONTRA-013 may now be false"
    fi
    skip "PR-07n" "no Landlock on this machine: PR-07 measured the unconfined case"
else
    LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" bypass.naab) 2>&1 )
    if ! pr07_ran; then
        skip "PR-07" "the shell block did not execute here -- UNMEASURABLE, not a pass"
    elif pr07_leaked; then
        bad "PR-07" "under Landlock a <<sh>> block read a blocked path -- the confinement did not apply"
    else
        ok "PR-07" "under Landlock the <<sh>> block ran and its read of the blocked path was refused"
    fi
    if ll_control_usable "$NAAB"; then
        LAST_OUTPUT=$( (cd "$W" && timeout 60s python3 "$LL_NOLL" "$NAAB" bypass.naab) 2>&1 )
        if pr07_leaked; then
            ok "PR-07n" "PINNED (CONTRA-013): without Landlock a <<sh>> block reads the blocked path (PR-07's matched control)"
        elif ! pr07_ran; then
            skip "PR-07n" "the shell block did not execute without Landlock -- UNMEASURABLE"
        else
            bad "PR-07n" "without Landlock the block ran but did not read the blocked path -- CONTRA-013 may now be false"
        fi
    else
        skip "PR-07n" "no_landlock.py cannot remove Landlock here -- PR-07 has no matched control"
    fi
fi

# --- PR-07b: embedded Python is the carve-out ------------------------------
# Only where Python IS embedded. A build without the in-process executor (the
# Windows CI build disables Python3 discovery) runs <<python>> as a subprocess
# with no audit hook -- i.e. as one of the subprocess languages PR-07 covers --
# so a read there is CONTRA-013's documented boundary, not a regression. The
# probe: an embedded block yields its value; the subprocess fallback yields null.
printf 'main { let v = <<python\n1+1\n>>\nprint("PYVAL=" + string(v)) }\n' > "$W/pyprobe.naab"
PY_PROBE=$( (cd "$W" && timeout 60s "$NAAB" --no-governance pyprobe.naab) 2>/dev/null )
case "$PY_PROBE" in *PYVAL=2*) PY_EMBEDDED=1 ;; *) PY_EMBEDDED=0 ;; esac
rm -f "$W/leaked.txt"
cat > "$W/pybypass.naab" <<EOF
main {
  <<python
with open("secret.txt") as src:
    open("leaked.txt", "w").write(src.read())
>>
  print("block ran")
}
EOF
LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" pybypass.naab) 2>&1 )
if [ "$PY_EMBEDDED" -ne 1 ]; then
    skip "PR-07b" "no embedded Python executor in this build (subprocess fallback has no audit hook) -- UNMEASURABLE"
elif grep -q POLICY_REACH_SECRET "$W/leaked.txt" 2>/dev/null; then
    bad "PR-07b" "embedded Python read a blocked path -- the audit hook does not consult the path policy"
elif grep <<<"$LAST_OUTPUT" -q "denied by sandbox policy"; then
    ok "PR-07b" "embedded Python is held: the open() was refused at the audit hook"
else
    skip "PR-07b" "the python block did not reach open() here -- UNMEASURABLE, not a pass"
fi

# --- PR-08: positive control for PR-07 -----------------------------------
# Without this, PR-07 passes on a build where blocked_paths enforces nothing,
# and the suite would be reporting a bypass of a gate that was never closed.
cat > "$W/direct.naab" <<EOF
main {
  let c = file.read("secret.txt")
  print("NAAB_READ_OK")
}
EOF
LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" direct.naab) 2>&1 )
case "$LAST_OUTPUT" in
    *NAAB_READ_OK*) bad "PR-08" "file.read reached a blocked path -- PR-07 proves nothing" ;;
    *)              ok   "PR-08" "the same path IS blocked for NAAb code (control for PR-07)" ;;
esac

# --- PR-09: the recommended remedy works ---------------------------------
cfg "restricted" "\"blocked_paths\": [\"./secret.txt\"]"
rm -f "$W/leaked.txt"
LAST_OUTPUT=$( (cd "$W" && timeout 60s "$NAAB" bypass.naab) 2>&1 )
if [ ! -s "$W/leaked.txt" ]; then
    ok "PR-09" "the resolution holds: \"restricted\" refuses the polyglot block"
else
    bad "PR-09" "\"restricted\" did not stop the bypass -- the advisory's remedy is wrong"
fi

# --- PR-10: advisory means advisory --------------------------------------
cfg "elevated" "\"blocked_paths\": [\"./secret.txt\"]"
printf 'main {\n  print("ran")\n}\n' > "$W/p.naab"
( cd "$W" && timeout 60s "$NAAB" p.naab >/dev/null 2>&1 )
RC=$?
if [ "$RC" -eq 0 ]; then
    ok "PR-10" "reporting it does not block the run (exit 0)"
else
    bad "PR-10" "the advisory blocked a run that passed before it existed (exit $RC)"
fi

report
[ "$FAIL" -eq 0 ] || exit 1
exit 0
