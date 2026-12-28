#!/usr/bin/env bash
# ============================================================
# test_secret_ordinary_use.sh -- code_quality.no_secrets beside ordinary use.
#
# A wider secret check has two ways to go wrong that its own examples do not
# show: it can refuse harmless conversations, and a filter written for one
# harmless example can let a real password through. Both happened at 665b8fb9
# (PR #457; observed 2026-12-28, each run beside master 54092e0d): code holding
# an empty password="" followed by a question ended the run, because the two
# messages were joined and the question read as the password; and any value with
# a space in it was let through, so a passphrase was no longer refused.
#
#   SO-00  CONTROL  a one-word password in the program is refused, exit 3
#   SO-01  a password of several words is refused too
#   SO-01b, c, d  a password shaped like a path, an address or a file name is
#          refused, as it was before the filters
#   SO-06  "api_key": "sk-your-key-here" is an example and passes
#   SO-07  ?token=refresh_flow, eyJ.. and "Bearer your-token-here" pass; the same
#          three with a value in them are refused
#   SO-08  error_password = "some words" passes, errors_db_password does not
#   SO-02  code with an empty password, then a question: both messages are sent
#   SO-03  the same with a token=None parameter
#   SO-04  ten ordinary messages in one conversation: all are sent
#   SO-04b a message naming `sk-learn-contrib`, then one with a long identifier:
#          joined they have the shape of a key, and are none
#   SO-05  CONTROL  a message that does hold a password is refused, exit 3, and
#                   never sent -- SO-02..04 are not passing because nothing scans
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
NAAB="${NAAB_UNDER_TEST:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
isolate_trust_store

PASS=0; FAIL=0; SKIP=0
pass() { echo "  PASS [$1] $2"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL [$1] $2"; echo "       -> ${3:-}"; FAIL=$((FAIL + 1)); }
unm()  { echo "  UNMEASURABLE [$1] $2"; SKIP=$((SKIP + 1)); }

if [ ! -x "$NAAB" ] && [ ! -x "$NAAB.exe" ]; then
    echo "  FAIL [SO-00] $NAAB not built"; exit 1
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/secretuse-XXXXXX")"
trap 'stop_stub 2>/dev/null; rm -rf "$W"' EXIT
export HOME="$W/home" GEMINI_API_KEY=stub-key; mkdir -p "$HOME"
unset http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY
RULES='"mode":"enforce","code_quality":{"no_secrets":{"enabled":true,"level":"hard"}}'

echo "=== The secret check beside ordinary use ==="

# --- the program's own text ------------------------------------------------
own() {  # own ID VALUE LABEL
    D="$W/$1"; mkdir -p "$D"; echo "{$RULES}" > "$D/govern.json"
    printf 'main {\n    let password = "%s"\n    print("RAN")\n}\n' "$2" > "$D/p.naab"
    OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?
    if [ "$RC" -eq 3 ] && ! grep -q '^RAN' <<<"$OUT" && grep -q 'no_secrets' <<<"$OUT"; then pass "$1" "$3"
    else fail "$1" "not refused (exit $RC): $3" "$(tail -2 <<<"$OUT" | tr '\n' ' ' | cut -c1-200)"; fi
}
own SO-00 "blue7table9seven" "CONTROL: a one-word password in the program is refused"
own SO-01 "blue table seven chairs" "a password of several words is refused"
own SO-01b "/blue/table/seven" "a password that looks like a path is refused"
own SO-01c "blue://table.seven" "a password that looks like an address is refused"
own SO-01d "bluetableseven.key" "a password that looks like a file name is refused"
# Settings in a Python block: an example value passes, a made-up real one does not.
settings() {
    D="$W/$1"; mkdir -p "$D"; echo "{$RULES}" > "$D/govern.json"
    printf 'main {\n    let n = <<python\ncfg = {"api_key": "%s"}\nlen(cfg)\n>>\n    print("RAN")\n}\n' "$2" > "$D/p.naab"
    OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?
}
settings SO-06 "sk-your-key-here"
if grep -q "No executor\|Python execution requires\|python3: not found" <<<"$OUT"; then unm SO-06 "no Python here"
elif [ "$RC" -eq 0 ] && grep -q '^RAN' <<<"$OUT"; then pass SO-06 "an example key in a block's settings passes"
else fail SO-06 "an example key was refused (exit $RC)" "$(tail -2 <<<"$OUT" | tr '\n' ' ' | cut -c1-200)"; fi

# Beside each harmless shape, the same shape with a value in it.
D="$W/SO-07"; mkdir -p "$D"; echo "{$RULES}" > "$D/govern.json"
look() { printf 'main {\n    let text = %s\n    print("RAN")\n}\n' "$2" > "$D/p.naab"
         OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?
         [ "$RC" -eq "$1" ] || bad="$bad $3(exit $RC)"; }
V="9f8e7d6c""5b4a3210"; bad=""
look 0 "\"https://example.com/auth?token=refresh_flow\"" url-word
look 3 "\"https://example.com/auth?token=$V\"" url-token
look 0 "\"eyJ..\"" jwt-stub
look 3 "\"eyJhbGciOiJub25lIn0"".eyJ1c2VyIjoidGFibGUifQ.\"" unsigned-jwt
look 0 "\"Authorization: Bearer your-token-here\"" bearer-example
look 3 "\"Authorization: Bearer $V-here\"" bearer-token
if [ -z "$bad" ]; then pass SO-07 "an address, a token and a header pass as examples and are refused with a value"
else fail SO-07 "wrong verdict for:$bad" ""; fi
own_named() { D="$W/$1"; mkdir -p "$D"; echo "{$RULES}" > "$D/govern.json"
    printf 'main {\n    let %s = "blue table seven chairs"\n    print("RAN")\n}\n' "$2" > "$D/p.naab"
    OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?; }
own_named SO-08 error_password; A=$RC; own_named SO-08b errors_db_password
if [ "$A" -eq 0 ] && [ "$RC" -eq 3 ]; then pass SO-08 "error_password holds a message, errors_db_password a password"
else fail SO-08 "error_password exit $A (0 expected), errors_db_password exit $RC (3 expected)" ""; fi

# --- messages to a model -----------------------------------------------------
printf '{"responses":[{"content":"ok","input_tokens":5,"output_tokens":5}]}\n' > "$W/fixture.json"
mkdir -p "$W/stub"
if ! start_stub "$W/fixture.json" "$W/stub"; then
    for i in SO-02 SO-03 SO-04 SO-04b SO-05; do unm "$i" "the stand-in model did not start"; done
else
    # talk ID MESSAGE... -> OUT, RC, N = messages answered
    talk() {
        D="$W/$1"; shift; mkdir -p "$D"
        printf '{%s,"agents":{"a":{"provider":"gemini","model":"m","api_key_env":"GEMINI_API_KEY","api_base":"http://127.0.0.1:%s"}}}\n' \
            "$RULES" "$STUB_PORT" > "$D/govern.json"
        { echo 'use agent'; echo 'use file'; echo 'main {'; echo '    let h = agent.create("a")'; } > "$D/p.naab"
        local i=0 m
        for m in "$@"; do
            i=$((i + 1)); printf '%s' "$m" > "$D/m$i.txt"
            printf '    agent.send(h, file.read("m%s.txt"))\n    print("SENT")\n' "$i" >> "$D/p.naab"
        done
        echo '}' >> "$D/p.naab"
        OUT="$(cd "$D" && timeout 60 "$NAAB" p.naab 2>&1)"; RC=$?
        N="$(grep -c '^SENT' <<<"$OUT")"
    }
    sent_all() {  # sent_all ID COUNT LABEL
        if [ "$RC" -eq 0 ] && [ "$N" -eq "$2" ]; then pass "$1" "$3"
        else fail "$1" "$3: stopped after $N of $2 (exit $RC)" "$(grep -E '<redacted>|etected' <<<"$OUT" | head -1 | cut -c1-160)"; fi
    }
    Q='Please explain the connection handling.'
    talk SO-02 'conn = connect(host="db", user="app", password="")' "$Q"
    sent_all SO-02 2 "code with an empty password, then a question"
    talk SO-03 'def call(url, token=None): return get(url, token=token)' "$Q"
    sent_all SO-03 2 "code with a token parameter, then a question"
    talk SO-04 'export API_KEY=' 'secret = ""' 'let token = ""' 'password:' "$Q" \
        'Where is the api_key read?' 'What does get_token return?' \
        'if password == "" { return false }' 'Show main.py' 'Thanks'
    sent_all SO-04 10 "ten ordinary messages in one conversation"
    talk SO-04b 'We use sk-learn-contrib here.' 'What does compute_feature_importance_matrix_for_all do?'
    sent_all SO-04b 2 "a package name, then a long identifier"
    before="$(cat "$W"/stub/req_*.json 2>/dev/null | grep -c 'blue7table9seven')"
    talk SO-05 'config: password = "blue7table9seven"'
    after="$(cat "$W"/stub/req_*.json 2>/dev/null | grep -c 'blue7table9seven')"
    seen="$(cat "$W"/stub/req_*.json 2>/dev/null | grep -c 'connection handling')"
    if [ "$seen" -eq 0 ]; then unm SO-05 "the stand-in model's record of requests cannot be read"
    elif [ "$RC" -eq 3 ] && [ "$N" -eq 0 ] && [ "$before" -eq 0 ] && [ "$after" -eq 0 ]; then
        pass SO-05 "CONTROL: a message holding a password is refused and never sent"
    else fail SO-05 "a message holding a password was not stopped (exit $RC, sent $N, on record $after)" ""; fi
fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $SKIP unmeasurable ==="
[ "$FAIL" -eq 0 ]
