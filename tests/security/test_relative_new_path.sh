#!/usr/bin/env bash
# ============================================================
# test_relative_new_path.sh — a bare relative path to a NEW file is resolved
#
# THE FAILURE THIS CATCHES
#
# checkPathAccess() canonicalized the target with weakly_canonical(), which
# returns a relative path UNCHANGED when its first component does not exist.
# A bare name for a file not yet on disk ("out.txt") therefore stayed relative
# while every policy entry is absolute, and no prefix ever matched it. Both
# directions were wrong, and only the bare spelling -- "./out.txt" resolved:
#
#   * allowed_paths ["."] refused file.write("out.txt") (fail-closed)
#   * an UNSIGNED project's govern.json.sig -- auto-protected, but not on
#     disk -- was writable as "govern.json.sig" (fail-OPEN: a forged
#     signature planted by the program it is meant to govern)
#
# Found converting the mid-run reload tests to an external swap operator: a
# Python block could not write a marker file in its own cwd.
#
#   RN-01  file.write of a bare new name under allowed_paths ["."] passes
#   RN-02  same for a <<python>> open(..., "w") (the hook asks the same
#          function), run where Linux Landlock does not confine the block
#          (tools/oscage/no_landlock.py), so the hook is the only judge
#   RN-02L with Landlock (Bundle 24 PR 4, decision 19) the confined Python
#          thread cannot create a file in the directory that holds govern.json
#          at all, whatever its name; RN-02Lc is its control, a new file in a
#          subdirectory of the same project is written
#   RN-03  a bare govern.json.sig in an unsigned project is blocked (VM)
#   RN-04  the tree-walker is refused under enforce (Bundle 2)
#   RN-05  same for a <<python>> write (without Landlock, like RN-02)
#   RN-06  CONTROL: a path OUTSIDE allowed_paths is still refused -- RN-01
#          cannot pass by the allowlist going quiet
#   RN-07  CONTROL: the "./" spelling keeps its verdict (it was always right)
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="$SCRIPT_DIR/../../build/naab-lang"
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/../helpers/tree_walk_refusal.sh"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
. "$SCRIPT_DIR/../helpers/landlock.sh"
setup_isolated_trust

PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> $3"; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2"; }

W="${TMPDIR:-/tmp}/naab-relnew-$$"
cleanup(){ teardown_isolated_trust; rm -rf "$W"; }
trap cleanup EXIT
mkdir -p "$W/proj" "$W/outside"
[ -x "$NAAB" ] || { echo "naab-lang not built at $NAAB"; exit 1; }
P="$W/proj"

echo "=== Bare relative paths to files that do not exist yet ==="

cfg() {  # $1 = filesystem object JSON
    printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"languages":{"allowed":["python"]},"capabilities":{"filesystem":%s}}\n' "$1" > "$P/govern.json"
}
run() { ( cd "$P" && timeout 60 "$NAAB" ${2:-} "$1" 2>&1 ); }
# The same run with Landlock removed: the hook alone decides the Python arms.
run_noll() { ( cd "$P" && timeout 60 python3 "$LL_NOLL" "$NAAB" "$1" 2>&1 ); }
NOLL=0; ll_control_usable "$NAAB" && NOLL=1
LLABI="$(ll_abi "$NAAB")"
naab_write() {  # $1 = path literal -> program file
    printf 'use file\nmain {\n  file.write("%s", "x")\n  print("WROTE")\n}\n' "$1" > "$P/w.naab"
}
py_write() {  # $1 = path literal -> program file
    cat > "$P/p.naab" <<EOF
main {
  let r = <<python
try:
    target = "$1"
    open(target, "w").write("x")
    r = "WROTE"
except PermissionError:
    r = "DENIED"
r
>>
  print("R=" + string(r))
}
EOF
}

cfg '{"mode":"write","allowed_paths":["."]}'
rm -f "$P/new1.txt"; naab_write new1.txt; out=$(run w.naab); rc=$?
if [ $rc -eq 0 ] && [ -f "$P/new1.txt" ]; then ok "RN-01" "file.write(\"new1.txt\") under allowed_paths [\".\"] passes"
else bad "RN-01" "bare new file refused (rc=$rc)" "$(grep -m1 -E 'rror' <<<"$out")"; fi

printf 'main { let v = <<python\n1+1\n>>\nprint(string(v)) }\n' > "$P/probe.naab"
probe_out=$(run probe.naab 2>/dev/null)
if ! grep -qx 2 <<<"$probe_out"; then
    skip "RN-02" "embedded Python executor unavailable (UNMEASURABLE)"
    PY=0
else
    PY=1
    if [ "$NOLL" = 1 ]; then
        rm -f "$P/new2.txt"; py_write new2.txt; out=$(run_noll p.naab)
        if grep -q 'R=WROTE' <<<"$out" && [ -f "$P/new2.txt" ]; then ok "RN-02" "a <<python>> write of a bare new name passes too (the hook, no Landlock)"
        else bad "RN-02" "python bare new-file write refused" "$(grep -m1 -E 'R=|rror' <<<"$out")"; fi
    else
        skip "RN-02" "cannot remove Landlock here (tools/oscage/no_landlock.py) -- UNMEASURABLE"
    fi
    if [ -n "$LLABI" ]; then
        mkdir -p "$P/sub"; rm -f "$P/new2L.txt" "$P/sub/new2L.txt"
        py_write sub/new2L.txt; out=$(run p.naab)
        if grep -q 'R=WROTE' <<<"$out" && [ -f "$P/sub/new2L.txt" ]; then
            ok "RN-02Lc" "CONTROL: with Landlock, a new file in a subdirectory is written"
            py_write new2L.txt; out=$(run p.naab)
            if grep -q 'R=DENIED' <<<"$out" && [ ! -e "$P/new2L.txt" ]; then ok "RN-02L" "with Landlock, a new file beside govern.json is refused (decision 19)"
            else bad "RN-02L" "a new file was created beside govern.json under Landlock" "$(grep -m1 -E 'R=|rror' <<<"$out")"; fi
        else
            bad "RN-02Lc" "the subdirectory write did not happen -- RN-02L proves nothing" "$(grep -m1 -E 'R=|rror' <<<"$out")"
            skip "RN-02L" "its control failed (UNMEASURABLE)"
        fi
    else
        skip "RN-02Lc" "no Landlock on this kernel (UNMEASURABLE)"
        skip "RN-02L" "no Landlock on this kernel (UNMEASURABLE)"
    fi
fi

# Unsigned project: govern.json.sig is auto-protected but does not exist.
cfg '{"mode":"write"}'
rm -f "$P/govern.json.sig"; naab_write govern.json.sig
out=$(run w.naab); rc=$?
if [ $rc -eq 3 ] && [ ! -e "$P/govern.json.sig" ]; then ok "RN-03" "a bare govern.json.sig is blocked in an unsigned project (VM)"
else bad "RN-03" "planted a signature file (rc=$rc exists=$([ -e "$P/govern.json.sig" ] && echo y || echo n))"; fi
rm -f "$P/govern.json.sig"

# RN-04 ran this on the tree-walker; under enforce it is now refused before
# anything runs (Bundle 2).
out=$(run w.naab --tree-walk); rc=$?
if tw_refused "$rc" "$out" && [ ! -e "$P/govern.json.sig" ]; then ok "RN-04" "the tree-walker is refused under enforce; nothing was written"
else bad "RN-04" "the tree-walker should be refused under enforce (rc=$rc)"; fi
rm -f "$P/govern.json.sig"

if [ "$PY" = 1 ] && [ "$NOLL" = 1 ]; then
    py_write govern.json.sig; out=$(run_noll p.naab)
    if grep -q 'R=DENIED' <<<"$out" && [ ! -e "$P/govern.json.sig" ]; then ok "RN-05" "a <<python>> write of a bare govern.json.sig is denied"
    else bad "RN-05" "python planted a signature file" "$(grep -m1 -E 'R=' <<<"$out")"; fi
    rm -f "$P/govern.json.sig"
else
    skip "RN-05" "embedded Python executor unavailable, or Landlock cannot be removed (UNMEASURABLE)"
fi

cfg '{"mode":"write","allowed_paths":["."]}'
naab_write ../outside/new3.txt; out=$(run w.naab); rc=$?
if [ $rc -eq 3 ] && [ ! -e "$W/outside/new3.txt" ]; then ok "RN-06" "CONTROL: a new file outside allowed_paths is still refused"
else bad "RN-06" "write outside allowed_paths went through (rc=$rc)"; fi

cfg '{"mode":"write"}'
naab_write ./govern.json.sig; out=$(run w.naab); rc=$?
if [ $rc -eq 3 ] && [ ! -e "$P/govern.json.sig" ]; then ok "RN-07" "CONTROL: ./govern.json.sig keeps its block"
else bad "RN-07" "the ./ spelling changed verdict (rc=$rc)"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
