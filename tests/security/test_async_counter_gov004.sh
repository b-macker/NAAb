#!/usr/bin/env bash
# Test V-GOV-004: an async fn's polyglot blocks count toward the run's
# limits.execution.polyglot_blocks, so spawning async work cannot run blocks
# past the limit.
#
# Rewritten 2026-12-12. Its programs did not parse (`function main()`,
# `async f()`) and its config's mode ("HARD") is not a mode, so no arm ever ran
# a program: T1 passed on the parse error's exit code, T2 and T3 read SKIP.
# The unknown-mode warning (A83(d)) contains "governance", which T2 grepped
# for, and turned its skip into a fail -- that is how it was found. Each arm
# now asserts what the program printed, or the refusal it raised.
#
#   T1  limit 1: main runs a block, then an async fn runs another -> refused
#       (exit 3, limits.execution.polyglot_blocks), the async block's value
#       never printed
#   T2  limit 1: main runs none, the async fn runs one -> its value printed,
#       exit 0 (T1's control: the limit is not refusing everything)
#   T3  no govern.json, --no-governance: the async fn runs two blocks -> both
#       values printed
# T1 can fail: under a limit of 2 the same program prints MAIN=2 and
# ASYNC=42, exit 0 (checked 2026-12-12), which T1 rejects; so an async fn
# whose block were not counted would turn it red. T2 is red for a limit that
# refuses any block.

# The trust store this suite sees is empty, whatever keys this machine trusts (D8).
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/../helpers/trust_setup.sh"; isolate_trust_store
NAAB="${NAAB_BIN:-$(dirname "$0")/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
PASS=0; FAIL=0; SKIP=0

pass() { echo "  PASS: $1"; ((PASS++)); }
fail() { echo "  FAIL: $1"; [ -n "${2:-}" ] && echo "       -> ${2:0:300}"; ((FAIL++)); }
skip() { echo "  SKIP: $1"; ((SKIP++)); }

WORK_DIR=$(mktemp -d)
trap 'rm -rf "$WORK_DIR"' EXIT
mkdir -p "$WORK_DIR/lim" "$WORK_DIR/none"

cat > "$WORK_DIR/lim/govern.json" <<'EOF'
{"version": "3.0", "mode": "enforce", "limits": {"execution": {"polyglot_blocks": 1}}}
EOF

echo "=== V-GOV-004: async work shares the run's polyglot block count ==="

cat > "$WORK_DIR/lim/t1.naab" <<'EOF'
async fn later() {
    let v = <<javascript
40 + 2
>>
    return v
}
main {
    let a = <<javascript
1 + 1
>>
    print("MAIN=" + string(a))
    print("ASYNC=" + string(await later()))
}
EOF
cat > "$WORK_DIR/lim/t2.naab" <<'EOF'
async fn later() {
    let v = <<javascript
40 + 2
>>
    return v
}
main {
    print("ASYNC=" + string(await later()))
}
EOF
cat > "$WORK_DIR/none/t3.naab" <<'EOF'
async fn later() {
    let a = <<javascript
1 + 2
>>
    let b = <<javascript
40 + 2
>>
    return string(a) + "," + string(b)
}
main {
    print("ASYNC=" + await later())
}
EOF

t2_out=$(cd "$WORK_DIR/lim" && "$NAAB" run t2.naab 2>&1); t2_rc=$?
t1_out=$(cd "$WORK_DIR/lim" && "$NAAB" run t1.naab 2>&1); t1_rc=$?

if ! grep -q '^ASYNC=42$' <<<"$t2_out" && ! grep -q 'polyglot_blocks' <<<"$t2_out"; then
    skip "T1/T2: the javascript executor did not run here (rc=$t2_rc)"
else
    if [ "$t2_rc" -eq 0 ] && grep -q '^ASYNC=42$' <<<"$t2_out"; then
        pass "T2: an async fn's one block under a limit of 1 runs (exit 0, value printed)"
    else fail "T2: an async fn within the limit was refused" "rc=$t2_rc $t2_out"; fi
    if [ "$t1_rc" -eq 3 ] && grep -q '^MAIN=2$' <<<"$t1_out" && grep -q 'polyglot_blocks' <<<"$t1_out" \
       && ! grep -q '^ASYNC=' <<<"$t1_out"; then
        pass "T1: main's block counts toward the async fn's: the second block is refused (exit 3)"
    else fail "T1: the async fn's block ran past the limit" "rc=$t1_rc $t1_out"; fi
fi

# T3 runs where no govern.json is discoverable: TMPDIR may sit under one.
d="$WORK_DIR/none"; found=0
while [ "$d" != "/" ]; do [ -e "$d/govern.json" ] && found=1; d="$(dirname "$d")"; done
if [ "$found" = 1 ]; then
    skip "T3: a govern.json sits above $WORK_DIR/none"
else
    t3_out=$(cd "$WORK_DIR/none" && "$NAAB" run --no-governance t3.naab 2>&1); t3_rc=$?
    if [ "$t3_rc" -eq 0 ] && grep -q '^ASYNC=3,42$' <<<"$t3_out"; then
        pass "T3: with no govern.json an async fn runs both blocks"
    elif ! grep -q 'ASYNC=' <<<"$t3_out"; then
        skip "T3: the javascript executor did not run here (rc=$t3_rc)"
    else fail "T3: without a config the async fn's blocks did not both run" "rc=$t3_rc $t3_out"; fi
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ $FAIL -eq 0 ]
