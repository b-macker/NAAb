#!/usr/bin/env bash
# ============================================================
# test_statement_exec_failure.sh -- a failed statement-mode .exec() raises (A276)
#
# THE DEFECT
#
# A persistent runtime's `.exec(text)` is run one of two ways. Both engines
# read text that starts with a statement keyword (a prefix list: `if `, `for `,
# `let `, `def `, `var `, ...) as a STATEMENT and call the executor's
# execute(), which reports a failure only by returning false -- the subprocess
# executors catch the error themselves. Both engines ignored that result, so a
# statement that failed returned null as if it had run, while the same failure
# as an EXPRESSION (executeWithReturn) raised an error a `try` catches.
# Observed on master b04b6fe9: `s.exec("if true; then echo in-if; exit 7; fi")`
# returned null; the shell, JavaScript and PHP routes all did.
#
# ARMS (each beside a control through the same runtime kind):
#   SE-00   reference: a failing EXPRESSION raises (it always did)
#   SE-01   a failing shell statement raises         SE-01c  a passing one runs
#   SE-02   a failing JavaScript statement raises    SE-02c  a passing one runs
#   SE-03   a failing PHP statement raises           SE-03c  a passing one runs
#   SE-TW   the tree-walker (audit config) raises too; it has its own copy
# Red first: on master b04b6fe9 SE-01, SE-02, SE-03 and SE-TW fail; SE-00 and
# every control pass.
# ============================================================
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB_OVERRIDE:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "  FAIL [SE-pre] naab-lang not built at $NAAB"; exit 1; }
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_stmtexec_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT
cat > "$W/govern.json" <<'EOF'
{"version": "3.0", "mode": "enforce",
 "security": {"sandbox_level": "elevated"},
 "capabilities": {"shell": {"enabled": true}},
 "languages": {"allowed": ["shell", "javascript", "php"]}}
EOF
has() { grep -qF -- "$1" <<<"$OUT"; }
run() { OUT=$(cd "$W" && timeout 60 "$NAAB" "$@" 2>&1); RC=$?; }

# prog FILE LANG FAILING_STMT PASSING_STMT: two runtimes, one per statement.
prog() {
    cat > "$W/$1" <<EOF
main {
  runtime a = $2.start()
  try {
    a.exec("$3")
    print("FAIL-RETURNED")
  } catch (e) {
    print("FAIL-RAISED")
  }
  runtime b = $2.start()
  try {
    b.exec("$4")
    print("OK-RAN")
  } catch (e) {
    print("OK-RAISED")
  }
}
EOF
}

cat > "$W/expr.naab" <<'EOF'
main {
  runtime t = shell.start()
  try {
    let x = t.exec("echo ok; exit 7")
    print("EXPR-RETURNED")
  } catch (e) {
    print("EXPR-RAISED")
  }
}
EOF
run expr.naab
if has "EXPR-RAISED"; then ok "SE-00" "reference: a failing expression-mode .exec() raises"
elif has "EXPR-RETURNED"; then bad "SE-00" "a failing expression returned" "$OUT"
else unm "SE-00" "the shell runtime did not run here (rc=$RC)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/       -> /'; fi

# arm ID LANG FILE: reads FAIL-*/OK-* from the program's output
arm() {
    local id="$1" what="$2"
    if ! has "OK-RAN" && ! has "OK-RAISED"; then
        unm "$id" "the $what runtime did not run here (rc=$RC)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/       -> /'; return
    fi
    if has "OK-RAN"; then ok "${id}c" "CONTROL: a $what statement that succeeds still runs"
    else bad "${id}c" "a $what statement that succeeds raised" "$OUT"; fi
    if has "FAIL-RAISED"; then ok "$id" "a $what statement that fails raises"
    else bad "$id" "a $what statement that fails returned as if it ran" "$OUT"; fi
}

prog sh.naab shell 'if true; then echo in-if; exit 7; fi' 'if true; then echo fine; fi'
run sh.naab; arm SE-01 shell

prog js.naab javascript 'let x = ;' 'let y = 2;'
run js.naab; arm SE-02 JavaScript

if command -v php >/dev/null 2>&1; then
    prog php.naab php "if (true) { exit(7); }" "if (true) { echo 'fine'; }"
    run php.naab; arm SE-03 PHP
else
    unm "SE-03" "php is not installed here"
fi

# The tree-walker is refused under enforce; it runs under audit, and has its
# own copy of the statement branch (call_dispatch.cpp).
mkdir -p "$W/tw"
sed 's/"mode": "enforce"/"mode": "audit"/' "$W/govern.json" > "$W/tw/govern.json"
cp "$W/sh.naab" "$W/tw/sh.naab"
OUT=$(cd "$W/tw" && timeout 60 "$NAAB" --tree-walk sh.naab 2>&1); RC=$?
if ! has "OK-RAN" && ! has "OK-RAISED"; then
    unm "SE-TW" "the tree-walker did not run the shell runtime here (rc=$RC)"; printf '%s\n' "$OUT" | head -4 | sed 's/^/       -> /'
elif has "FAIL-RAISED" && has "OK-RAN"; then ok "SE-TW" "the tree-walker raises on a failed statement and runs a passing one"
else bad "SE-TW" "the tree-walker returned on a failed statement, or raised on a passing one" "$OUT"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
