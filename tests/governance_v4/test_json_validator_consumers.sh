#!/usr/bin/env bash
# ============================================================
# test_json_validator_consumers.sh -- the agent output contract and
# orchestra.enforce_convergence decide a JSON value's type and keys through
# the one validator, include/naab/shape.h, and answer exactly as before
# (Bundle 23 PR 2; the owner folded A241's open consolidation into PR 2)
#
# Before, each had its own copy of the JSON type table (A241's row): the
# output contract its five names, orchestra its key check, and pipeline shapes
# would have been a third. Now valueTypeMatches(), hasKey() and member() are
# the one decision; each caller keeps its own words. No arm in any suite read
# a contract's field_types or orchestra's required_fields at run time before
# this one, so the expected answers below are master's (a 62ed81e8 build;
# 58479874 changed neither caller), observed, and the branch must give the
# same, byte for byte.
#
#   JV-00  CONTROL: the stub answers and a reply meeting the contract passes
#   JV-01  a contract's required field and field_types over seven replies:
#          missing key (an object and a list), each of the five type names
#          mismatched, an unknown type name ("integer") that matches nothing,
#          and a reply that is not JSON
#   JV-02  orchestra.enforce_convergence required_fields over ten replies:
#          an object with and without the keys, a list, a string, not JSON,
#          extra keys, an empty spec
#
# Kill table (each mutant applied alone to src/runtime/shape.cpp, rebuilt,
# this suite run; observed 2026-11-30 on the default build):
#   V1 Number matches integers only (is_number_integer) -> JV-01 (n = 1.5)
#   V2 "boolean" maps to Never                          -> JV-00, JV-01
#   V3 hasKey() true for any parsed value               -> JV-01, JV-02
#   V4 jsonTypeNameOf() prints "number" for every value -> JV-01
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
STUB_PORT=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_jvcons_XXXXXX")
cleanup() { stop_stub 2>/dev/null; rm -rf "$TEST_TMP"; }
trap cleanup EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/      /'; }
echo "=== test_json_validator_consumers.sh ==="
if [ ! -x "$NAAB" ]; then echo "  UNMEASURABLE: naab-lang not built"; exit 1; fi
export FAKE_KEY_JV="fake-key-jv"

# ---- the output contract ------------------------------------------------------------
D="$TEST_TMP/contract"; mkdir -p "$D"
python3 - "$D/fixture.json" <<'PY'
import json, sys
replies = ['{"a":"x","n":1,"b":true,"l":[],"o":{}}', '{"n":1}', '["a"]', '{"a":"x","n":"1"}',
           '{"a":"x","n":1.5,"b":1}', '{"a":"x","i":1}', 'not json', '{"a":"x","o":[]}']
json.dump({"responses": [{"content": r} for r in replies]}, open(sys.argv[1], "w"))
PY
if ! start_stub "$D/fixture.json" "$D"; then fail JV-00 "the agent stub did not start"; echo "Result: $PASS passed, $FAIL failed"; exit 1; fi
cat > "$D/govern.json" <<EOF
{"mode": "enforce", "security": {"sandbox_level": "elevated"},
 "agents": {"w": {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:$STUB_PORT",
   "api_key_env": "FAKE_KEY_JV", "max_tokens": 50, "retry": {"max_attempts": 1},
   "output_contract": {"format": "json", "required_fields": ["a"],
     "field_types": {"n": "number", "b": "boolean", "l": "array", "o": "object", "i": "integer"}}}}}
EOF
cat > "$D/t.naab" <<'EOF'
use agent
main {
    let h = agent.create("w")
    let i = 0
    while i < 8 {
        try {
            let r = agent.send(h, "go " + string(i))
            print("CASE " + string(i) + " OK")
        } catch (e) {
            let m = string(e)
            let k = m.indexOf("Violation: ")
            if k >= 0 {
                let rest = m.substring(k + 11, len(m))
                let nl = rest.indexOf("\n")
                if nl >= 0 { rest = rest.substring(0, nl) }
                print("CASE " + string(i) + " VIOLATION " + rest)
            } else {
                print("CASE " + string(i) + " ERR " + m.substring(0, 80))
            }
        }
        i = i + 1
    }
}
EOF
OUT=$(cd "$D" && timeout 60 "$NAAB" run t.naab 2>&1); RC=$?
stop_stub
GOT=$(grep '^CASE' <<<"$OUT")
if [ "$RC" -eq 0 ] && grep -qx 'CASE 0 OK' <<<"$GOT"; then
    pass JV-00 "CONTROL: the stub answers and a reply meeting the contract passes"
else fail JV-00 "the harness does not reach the contract (rc=$RC); JV-01 is UNMEASURABLE" "$OUT"; fi
EXPECT_CONTRACT="CASE 0 OK
CASE 1 VIOLATION missing required field 'a'
CASE 2 VIOLATION missing required field 'a'
CASE 3 VIOLATION field 'n' type mismatch (expected number, got string)
CASE 4 VIOLATION field 'b' type mismatch (expected boolean, got number)
CASE 5 VIOLATION field 'i' type mismatch (expected integer, got number)
CASE 6 VIOLATION JSON parse failed: [json.exception.parse_error.101] parse error at line 1, column 2: syntax error while parsing value - invalid literal; last read: 'no'
CASE 7 VIOLATION field 'o' type mismatch (expected object, got array)"
if [ "$GOT" = "$EXPECT_CONTRACT" ]; then
    pass JV-01 "the contract's keys and types over seven replies answer as master did"
else fail JV-01 "a contract answer changed" "$(diff <(printf '%s\n' "$EXPECT_CONTRACT") <(printf '%s\n' "$GOT"))"; fi

# ---- orchestra.enforce_convergence ---------------------------------------------------
D="$TEST_TMP/orch"; mkdir -p "$D"
cat > "$D/o.naab" <<'EOF'
use orchestra
main {
    let spec = {"required_fields": ["a", "b"]}
    let cases = ["{\"a\":1,\"b\":2}", "{\"a\":1}", "[\"a\",\"b\"]", "\"a\"", "not json", "{\"b\":null,\"a\":{\"x\":[1]}}", "{}", "{\"a\":1,\"b\":2,\"c\":3}"]
    for c in cases {
        let r = orchestra.enforce_convergence(c, spec)
        print("CASE " + c + " => valid=" + string(r.get("valid")) + " err=" + string(r.get("error")))
    }
    let r2 = orchestra.enforce_convergence("{\"a\":1}", {"required_fields": []})
    print("EMPTYSPEC valid=" + string(r2.get("valid")))
    let r3 = orchestra.enforce_convergence("nope", {"required_fields": []})
    print("EMPTYSPEC-NONJSON valid=" + string(r3.get("valid")) + " err=" + string(r3.get("error")))
}
EOF
OUT=$(cd "$D" && timeout 60 "$NAAB" run --no-governance o.naab 2>&1); RC=$?
GOT=$(grep -E '^(CASE|EMPTY)' <<<"$OUT")
EXPECT_ORCH=$(cat <<'EXP'
CASE {"a":1,"b":2} => valid=true err=null
CASE {"a":1} => valid=false err=missing required field: b
CASE ["a","b"] => valid=false err=missing required field: a
CASE "a" => valid=false err=missing required field: a
CASE not json => valid=false err=JSON parse failed: [json.exception.parse_error.101] parse error at line 1, column 2: syntax error while parsing value - invalid literal; last read: 'no'
CASE {"b":null,"a":{"x":[1]}} => valid=true err=null
CASE {} => valid=false err=missing required field: a
CASE {"a":1,"b":2,"c":3} => valid=true err=null
EMPTYSPEC valid=true
EMPTYSPEC-NONJSON valid=false err=JSON parse failed: [json.exception.parse_error.101] parse error at line 1, column 2: syntax error while parsing value - invalid literal; last read: 'no'
EXP
)
if [ "$RC" -eq 0 ] && [ "$GOT" = "$EXPECT_ORCH" ]; then
    pass JV-02 "orchestra's required_fields over ten replies answer as master did"
else fail JV-02 "an orchestra answer changed (rc=$RC)" "$(diff <(printf '%s\n' "$EXPECT_ORCH") <(printf '%s\n' "$GOT"))"; fi

echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
