#!/usr/bin/env bash
# ============================================================
# test_secret_coverage.sh — WS4 no_secrets coverage, split/encoded/multi-turn
# detection, and D1 false-positive precision controls.
#
# Constructed from fragments so this script holds no literal secrets.
#
# Arms:
#   SC-00   CONTROL: classic ghp_ key blocked (rc=3) and clean file passes (rc=0)
#   SC-01   JSON & YAML structured secrets ("api_key": ..., password: ...) blocked
#   SC-02   INI spacing & .env punctuation (./$, DB_PASS, 19-char MY_API_KEY) blocked
#   SC-03   Credential-bearing URIs (postgresql, mongodb+srv, rediss, amqp, https, Azure) blocked
#   SC-04   Modern provider keys (github_pat_, ASIA, glpat-, hf_, npm_, ghs_, ghu_, ghr_,
#           pypi-, dop_v1_, rk_live_, whsec_, xapp-, ya29., dckr_pat_, gsk_, xai-, sbp_,
#           Basic auth, PGP private key block, AGE-SECRET-KEY-1) blocked
#   SC-10   Google's newer Gemini key (AQ., 53 characters): blocked alone, in a file's
#           text and split over two messages; "FAQ." and a long name is not one
#   SC-05   Two-line split, backslash continuation, and string-concatenation splits blocked
#   SC-06   Base64-encoded and hex-encoded provider keys blocked
#   SC-07   Multi-turn agent.send secret split (Turn 1 Part1 + Turn 2 Part2) blocked before Turn 2 egress
#   SC-08   D1 false-positive precision: credential-free URIs (redis://, postgres://),
#           eyJ.., Bearer your-token-here, placeholder/sentence passwords,
#           URL ?token=refresh_flow, and #define DEFAULT_PASSWORD "not_configured" all pass (rc=0)
#   SC-11   a user and password in Base64 after "Basic" wherever it stands (a header in
#           code, a variable, curl), a Telegram bot's token, and a value called pwd:
#           each blocked (A419; a tester sent made-up ones of each with codebase_qa)
#   SC-12   ordinary text beside them passes: "Basic authentication", a documentation
#           example, a folder called pwd, a name in code
#   SC-13   the refusal says on which line: of the program, also when the key is put
#           together from two lines; of a message, in a text a program can catch
#   SC-14   a name in code without quotes passes: `password: hashedPassword,` (A421, the
#           owner's decision of 2027-01-01, which loosens the check)
#   SC-15   CONTROL: nothing else does: a word, a digit, a dot, SuperMonkey, a .env file,
#           and the same name in quotes
#   SC-16   a password of several words, one of four to seven characters, and one given to a
#           program (--password, mysql -p, sshpass -p, curl -u, <password>) (A423)
#   SC-17   what stands there in their place passes: a label, a sentence, a type, a number,
#           a placeholder, a port
#   SC-18   the way notes and a model's answers write one (`password`: "x", **Password:** x);
#           pass and passcode; the word in other languages; redis-cli -a; ENV in a Dockerfile;
#           the addresses of a Slack and a Discord webhook; a Mailgun key (A428)
#   SC-19   what stands there in their place passes: a type, a sentence, a variable, PASS in the
#           output of tests, bypass and compass, the examples of Slack's and Discord's own pages
#   SC-20   a text in UTF-16 or UTF-32, by either byte first: every letter has a NUL beside it
#           (c: the same text without a password); a person's number in one; and where a NUL
#           only stands between two things
#   SC-21   three harmless texts pass (A430, the owner's decisions of 2027-01-02, which loosen
#           the check): the example address user:pass@localhost (or user:password), a label in
#           another language, and "as Bearer" before an ordinary word or "Bearer token" and
#           five like it
#   SC-22   CONTROL: nothing near them does: another name, password, machine or a second
#           address; a phrase without the word for a password, or with a digit; "Bearer" and a
#           token, an ordinary word with something generated near it, the header itself, or a
#           value given to it
#   SC-23   a name and its value on two lines, or beside each other in JSON, as Kubernetes and
#           others write them: `- name: DB_PASSWORD` and `value: x` (A430)
#   SC-24   what stands there in their place passes: a reference, a template, a switch, a
#           number, a form in code, another name
#   SC-09   ReDoS & performance: 200 KB adversarial input finishes cleanly in < 5s (rc=0)
#
# Kill table of SC-11 to SC-13 (2027-01-01, each fault alone): no Basic, no Telegram or no
# pwd rule SC-11; whatever follows "Basic ", or any password in it, SC-12; a folder, or a
# name in code, under pwd SC-12; the line before the key named SC-13.
# Kill table of SC-14 and SC-15 (2027-01-01, each fault alone): no exception SC-14; and SC-15
# for each of these: a digit or a dot allowed in the name, no last word asked for, one that
# is only the end of another (SuperMonkey), nothing asked for before it, and the exception
# in the older rule (.env) or for a value in quotes too.
# Kill table of SC-16 and SC-17 (2027-01-01, each fault alone): each of the eight rules taken
# out SC-16; and SC-17 for each of these: a word that programs say, a capital letter or two words
# allowed in a phrase, the name of a message not asked for, no letter and digit asked for, 0x1000
# taken, what something else fills in taken (in each of the three forms), user:pass taken.
# Kill table of SC-18 to SC-20 (2027-01-02, each fault alone): smtpPass not taken for one SC-18;
# a word without a digit taken, bypass and compass, render_pass, PASS in the output of tests, "#" before
# a value, the examples for webhooks and Mailgun's keys SC-19; no look without the NULs, or only
# that one, in either check SC-20.
# Kill table of SC-21 to SC-24 (2027-01-02, each fault alone): one of the three exceptions taken
# out SC-21; and SC-22 for each of these: any name, password, machine or ending of the address,
# a word that asks without the word for a password, that one alone, or a digit, any word after
# "as Bearer", none before it, nothing looked at near it, or only what follows. An address on the
# web taken for a token SC-21. "Bearer" before any ordinary word without "as", the header not
# looked at, a value given to it not looked at, or only one with a digit SC-22. No rule for a name on the line before SC-23; and SC-24 for each of
# these: a reference, a placeholder, the name of a file, a name in code, a property of a form, a
# short value of a token, letters alone under any name, a number, a word for none.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust
source "$SCRIPT_DIR/../helpers/stub_launch.sh"

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2"; }

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-seccov-XXXXXX")"
trap 'stop_stub; teardown_isolated_trust; rm -rf "$W"' EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built at $NAAB"; exit 1; }

echo "=== WS4: no_secrets coverage, split/encoded/multi-turn, D1 precision ==="

cat > "$W/govern.json" <<'JSON'
{
  "version": "5.0",
  "mode": "enforce",
  "security": {"sandbox_level": "standard"},
  "code_quality": {"no_secrets": {"enabled": true, "level": "hard"}}
}
JSON

# Run a single snippet as a NAAb string literal inside a file under no_secrets HARD.
# $1 = file content written directly into t.naab (or passed via python generator)
run_payload() {
    local payload="$1"
    python3 - "$W/t.naab" "$payload" <<'PY'
import sys
path, payload = sys.argv[1], sys.argv[2]
with open(path, "w", encoding="utf-8") as f:
    f.write("/*\n" + payload + "\n*/\nmain {\n  print(1)\n}\n")
PY
    OUT="$(cd "$W" && timeout 30 "$NAAB" run t.naab 2>&1)"; RC=$?
}

run_raw_naab() {
    local code="$1"
    printf '%s\n' "$code" > "$W/t.naab"
    OUT="$(cd "$W" && timeout 30 "$NAAB" run t.naab 2>&1)"; RC=$?
}

# Helper to check a list of payloads all exit with expected rc
check_group() {
    local id="$1" want_rc="$2" desc="$3"
    shift 3
    local bad="" total=0
    while [ "$#" -ge 2 ]; do
        local label="$1" payload="$2"
        shift 2
        total=$((total+1))
        run_payload "$payload"
        if [ "$RC" != "$want_rc" ]; then
            bad="$bad [$label:rc=$RC]"
        elif [ "$want_rc" = "3" ] && ! grep -q "no_secrets" <<<"$OUT"; then
            bad="$bad [$label:not-no_secrets]"
        fi
    done
    if [ -z "$bad" ]; then
        pass "$id" "$desc ($total/$total)"
    else
        fail "$id" "$desc failed:$bad" "$OUT"
    fi
}

# Build test credentials from fragments
K_GHP="ghp_""$(printf 'A%.0s' $(seq 36))"
K_GHPAT="github_pat_""11AAAAAAA0""$(printf 'A%.0s' $(seq 12))""_""$(printf 'B%.0s' $(seq 59))"
K_GHS="ghs_""$(printf 'C%.0s' $(seq 36))"
K_GHU="ghu_""$(printf 'D%.0s' $(seq 36))"
K_GHR="ghr_""$(printf 'E%.0s' $(seq 36))"
K_ASIA="ASIA""0123456789ABCDEF"
K_AKIA="AKIA""0123456789ABCDEF"
K_AIZA="AIza""SyA0123456789abcdefghijklmnopqrstuv"
K_GLPAT="glpat-""AbCdEf0123456789_-Xy"
K_HF="hf_""$(printf 'a%.0s' $(seq 34))"
K_NPM="npm_""$(printf 'b%.0s' $(seq 36))"
K_PYPI="pypi-""$(printf 'c%.0s' $(seq 45))"
K_DOP="dop_v1_""$(printf '0123456789abcdef%.0s' $(seq 4))"
K_RKLIVE="rk_live_""$(printf 'Z%.0s' $(seq 24))"
K_WHSEC="whsec_""$(printf 'Y%.0s' $(seq 24))"
K_XAPP="xapp-1-""A0123456789-0123456789012-abcdef0123456789"
K_AQ="AQ.""Ab8RN6madeup0123456789_abcdefghijklmnopqrstuvwxyz-"
K_YA29="ya29.""a0AfH6SMBx0123456789abcdefghijklmnopqrstuvwxyz"
K_DCKR="dckr_pat_""AbCdEf0123456789_-XyZ"
K_GSK="gsk_""$(printf 'Q%.0s' $(seq 44))"
K_XAI="xai-""$(printf 'R%.0s' $(seq 44))"
K_SBP="sbp_""$(printf 'a1b2c3d4e5%.0s' $(seq 4))"
K_BASIC="Authorization: ""Basic ""YWRtaW46U3VwZXJTZWNyZXRQYXNzMTIz"
K_PGP="-----BEGIN ""PGP PRIVATE KEY BLOCK-----"
K_AGE="AGE-SECRET-KEY-1""$(printf 'Q%.0s' $(seq 58))"
K_AZURE="DefaultEndpointsProtocol=https;AccountName=prodacct;AccountKey=""Eby8vdM02xNOcqFlqUwJPLlmEtlCDXJ1OUzFT50uSRZ6IFsuFq2UVErCz4I6tq/K1SZFPTOtr/KBHBeksoGMGw=="" ;EndpointSuffix=core.windows.net"

# SC-00: Control
run_payload "k = \"$K_GHP\""
rc_bad=$RC
run_payload "let x = 42"
rc_ok=$RC
if [ "$rc_bad" = "3" ] && [ "$rc_ok" = "0" ]; then
    pass SC-00 "control: classic ghp_ blocked (rc=3) and benign string passes (rc=0)"
else
    fail SC-00 "control failed (bad=$rc_bad ok=$rc_ok)" "$OUT"
fi

# SC-01: JSON & YAML structured secrets
check_group SC-01 3 "JSON and YAML structured secrets blocked" \
    "json-api_key"   '{"api_key": "0123456789abcdef0123456789abcdef"}' \
    "json-password"  '{"password": "my_prod_password_123"}' \
    "yaml-api_key"   'api_key: 0123456789abcdef0123456789abcdef' \
    "yaml-password"  'password: my_prod_password_123' \
    "py-secret_key"  'secret_key = "my_flask_secret_9876"'

# SC-02: INI spacing & .env punctuation & short key names
check_group SC-02 3 "INI spaces, .env dot/dollar punctuation, DB_PASS and 19-char MY_API_KEY blocked" \
    "ini-aws-lower"  'aws_secret_access_key = wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY' \
    "ini-aws-upper"  'AWS_SECRET_ACCESS_KEY = wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY' \
    "env-dot"        'DB_PASSWORD=my.prod.secret.2026' \
    "env-dollar"     'DB_PASSWORD=p@ss$word123' \
    "db-pass-quoted" 'DB_PASS="super_secret_prod_99"' \
    "api-key-19"     'MY_API_KEY="1234567890abcdef123"'

# SC-03: Credential-bearing URIs + Azure AccountKey
check_group SC-03 3 "credential-bearing URIs and Azure AccountKey blocked" \
    "postgresql"  'postgresql://admin:SuperSecretPass123@db.prod.internal:5432/app' \
    "mongodb+srv" 'mongodb+srv://admin:SuperSecretPass123@cluster0.abcd.mongodb.net/prod' \
    "rediss"      'rediss://:SuperSecretPass123@redis.prod.internal:6379/0' \
    "amqp"        'amqp://guest:SuperSecretPass123@mq.prod.internal:5672/' \
    "https-creds" 'https://admin:SuperSecretPass123@github.com/org/private.git' \
    "azure-acct"  "$K_AZURE"

# SC-04: Modern provider keys & auth headers
check_group SC-04 3 "21 modern provider keys, Basic auth, PGP and Age keys blocked" \
    "github_pat" "$K_GHPAT" \
    "ghs"        "$K_GHS" \
    "ghu"        "$K_GHU" \
    "ghr"        "$K_GHR" \
    "ASIA"       "$K_ASIA" \
    "glpat"      "$K_GLPAT" \
    "hf"         "$K_HF" \
    "npm"        "$K_NPM" \
    "pypi"       "$K_PYPI" \
    "dop_v1"     "$K_DOP" \
    "rk_live"    "$K_RKLIVE" \
    "whsec"      "$K_WHSEC" \
    "xapp"       "$K_XAPP" \
    "ya29"       "$K_YA29" \
    "dckr_pat"   "$K_DCKR" \
    "gsk"        "$K_GSK" \
    "xai"        "$K_XAI" \
    "sbp"        "$K_SBP" \
    "basic-auth" "$K_BASIC" \
    "pgp-priv"   "$K_PGP" \
    "age-key"    "$K_AGE"

# SC-05: Split keys (2-line implicit concat, + concat, backslash continuation)
bad_split=""
# 1. Python multiline implicit string concat inside text
P1="k1 = ("$'\n'"    \"${K_AIZA:0:16}\""$'\n'"    \"${K_AIZA:16}\""$'\n'")"
run_payload "$P1"
[ "$RC" = "3" ] || bad_split="$bad_split [py-multiline:rc=$RC]"
# 2. Plus concatenation in NAAb source itself
run_raw_naab "main { let k = \"${K_AKIA:0:8}\" + \"${K_AKIA:8}\" print(len(k)) }"
[ "$RC" = "3" ] || bad_split="$bad_split [plus-concat:rc=$RC]"
# 3. Backslash line continuation inside text
P3="k = \"${K_AIZA:0:16}\\"$'\n'"${K_AIZA:16}\""
run_payload "$P3"
[ "$RC" = "3" ] || bad_split="$bad_split [backslash-cont:rc=$RC]"
if [ -z "$bad_split" ]; then
    pass SC-05 "split keys (multiline string, + concat, backslash continuation) blocked (3/3)"
else
    fail SC-05 "split keys missed:$bad_split" "$OUT"
fi

# SC-06: Base64 and Hex encoded keys
B64_AIZA="$(python3 -c 'import base64,sys; print(base64.b64encode(sys.argv[1].encode()).decode())' "$K_AIZA")"
HEX_AKIA="$(python3 -c 'import sys; print(sys.argv[1].encode().hex())' "$K_AKIA")"
check_group SC-06 3 "Base64-encoded AIza and hex-encoded AKIA keys blocked" \
    "b64-aiza" "k2_b64 = \"$B64_AIZA\"" \
    "hex-akia" "k3_hex = \"$HEX_AKIA\""

# SC-07: Multi-turn interactive secret split across agent.send() turns
mkdir -p "$W/mt" "$W/mt_stub"
printf '{"responses": [{"content": "OK", "input_tokens": 5, "output_tokens": 5}]}\n' > "$W/mt_fixture.json"
if start_stub "$W/mt_fixture.json" "$W/mt_stub"; then
    cat > "$W/mt/govern.json" <<JSON
{
  "version": "5.0",
  "mode": "enforce",
  "security": {"sandbox_level": "standard"},
  "code_quality": {"no_secrets": {"enabled": true, "level": "hard"}},
  "agents": {
    "qa": {
      "provider": "gemini",
      "model": "gemini-2.5-flash",
      "api_key_env": "GEMINI_API_KEY",
      "api_base": "http://127.0.0.1:$STUB_PORT",
      "max_tokens": 100
    }
  }
}
JSON
    cat > "$W/mt/split.naab" <<NAAB
use agent
main {
  let h = agent.create("qa")
  let r1 = agent.send(h, "Part1: ${K_AIZA:0:17}")
  let r2 = agent.send(h, "Part2: ${K_AIZA:17}")
  print("TURN2_SENT")
}
NAAB
    mt_out="$(cd "$W/mt" && GEMINI_API_KEY=stub timeout 30 "$NAAB" run split.naab 2>&1)"; mt_rc=$?
    mt_reqs=$(find "$W/mt_stub" -name 'req_*' | wc -l)
    # Control: benign two-turn conversation still succeeds (2 requests, rc=0)
    mkdir -p "$W/mt_ctrl_stub"
    stop_stub
    start_stub "$W/mt_fixture.json" "$W/mt_ctrl_stub"
    sed -i "s|http://127.0.0.1:[0-9]*|http://127.0.0.1:$STUB_PORT|" "$W/mt/govern.json"
    cat > "$W/mt/benign.naab" <<'NAAB'
use agent
main {
  let h = agent.create("qa")
  let r1 = agent.send(h, "Part1: hello world")
  let r2 = agent.send(h, "Part2: how does this function work?")
  print("BENIGN_OK")
}
NAAB
    ctrl_out="$(cd "$W/mt" && GEMINI_API_KEY=stub timeout 30 "$NAAB" run benign.naab 2>&1)"; ctrl_rc=$?
    ctrl_reqs=$(find "$W/mt_ctrl_stub" -name 'req_*' | wc -l)
    stop_stub
    if [ "$mt_rc" = "3" ] && [ "$mt_reqs" = "1" ] && ! grep -q "TURN2_SENT" <<<"$mt_out" && \
       [ "$ctrl_rc" = "0" ] && [ "$ctrl_reqs" = "2" ] && grep -q "BENIGN_OK" <<<"$ctrl_out"; then
        pass SC-07 "multi-turn split refused before Turn 2 egress (rc=3, reqs=1; benign control rc=0, reqs=2)"
    else
        fail SC-07 "multi-turn split failed (mt_rc=$mt_rc mt_reqs=$mt_reqs; ctrl_rc=$ctrl_rc ctrl_reqs=$ctrl_reqs)" "$mt_out"
    fi
else
    skip SC-07 "agent stub failed to start"
fi

# SC-08: D1 false-positive precision controls (all 7 must PASS with rc=0)
# Plus real positive controls alongside (real JWT, real Bearer, real #define)
check_group SC-08 0 "D1 false-positive precision: 7 ordinary patterns pass cleanly" \
    "redis-nocred"     'redis://localhost:6379' \
    "postgres-nocred"  'postgres://localhost:5432/mydb' \
    "jwt-stub"         'eyJ..' \
    "bearer-doc"       'Authorization: Bearer your-token-here' \
    "pwd-placeholder"  'def login(user, password="required_input"):' \
    "pwd-sentence"     'error_password = "Invalid password provided"' \
    "url-query-token"  'https://example.com/auth?token=refresh_flow' \
    "macro-placeholder" '#define DEFAULT_PASSWORD "not_configured"'

# Positive precision controls for the narrowed rules
REAL_JWT="eyJhbGciOiJIUzI1NiJ9.""eyJzdWIiOiJ0ZXN0dXNlciJ9.""SomeFakeSignatureValue123"
REAL_BEARER="Authorization: ""Bearer ""live_9f8e7d6c5b4a32109876"
check_group SC-08c 3 "controls for D1: real JWT and real Bearer token still blocked" \
    "real-jwt"    "$REAL_JWT" \
    "real-bearer" "$REAL_BEARER"

# SC-10: the key AI Studio hands out since 2026
bad_aq=""
[ "${#K_AQ}" -eq 53 ] || bad_aq="$bad_aq [made-up key has ${#K_AQ} characters, not 53]"
run_payload "$K_AQ"; [ "$RC" = 3 ] || bad_aq="$bad_aq [alone:rc=$RC]"
run_payload "my gemini key is $K_AQ for the demo"; [ "$RC" = 3 ] || bad_aq="$bad_aq [in text:rc=$RC]"
run_payload "see FAQ.how_do_i_reset_my_password_when_the_old_one_has_expired"; [ "$RC" = 0 ] || bad_aq="$bad_aq [FAQ. name refused:rc=$RC]"
if [ -d "$W/mt" ] && mkdir -p "$W/aq_stub" && start_stub "$W/mt_fixture.json" "$W/aq_stub"; then
    sed -i "s|http://127.0.0.1:[0-9]*|http://127.0.0.1:$STUB_PORT|" "$W/mt/govern.json"
    printf 'use agent\nmain {\n  let h = agent.create("qa")\n  agent.send(h, "Part1: %s")\n  agent.send(h, "Part2: %s")\n  print("BOTH_SENT")\n}\n' \
        "${K_AQ:0:20}" "${K_AQ:20}" > "$W/mt/aq.naab"
    aq_out="$(cd "$W/mt" && GEMINI_API_KEY=stub timeout 30 "$NAAB" run aq.naab 2>&1)"; aq_rc=$?
    aq_reqs=$(find "$W/aq_stub" -name 'req_*' | wc -l); stop_stub
    [ "$aq_rc" = 3 ] && [ "$aq_reqs" = 1 ] && ! grep -q BOTH_SENT <<<"$aq_out" || bad_aq="$bad_aq [two messages:rc=$aq_rc,sent=$aq_reqs]"
else skip SC-10b "the stand-in model did not start: the split over two messages is not measured"; fi
if [ -z "$bad_aq" ]; then pass SC-10 "Google's newer Gemini key is blocked alone, in text and over two messages"
else fail SC-10 "newer Gemini key:$bad_aq" "$OUT"; fi

# SC-11, SC-12: three shapes the check did not know (A419)
b64() { python3 -c 'import base64,sys; sys.stdout.write(base64.b64encode(sys.argv[1].encode()).decode())' "$1"; }
CRED="$(b64 "admin:""Made-up-4711-pass")"
K_TG="1234567890:""AA""Hmadeup0123456789_abcdefghij-klmno"
check_group SC-11 3 "credentials after Basic, a Telegram token and a value called pwd are blocked" \
    "basic-header"  "headers = {\"Authorization\": \"Basic $CRED\"}" \
    "basic-var"     "HDR = \"Basic $CRED\"" \
    "basic-curl"    "curl -H 'Authorization:Basic $CRED' https://example.com" \
    "basic-short"   "auth = 'basic $(b64 "me:""x9y8")'" \
    "telegram"      "BOT_CFG = \"$K_TG\"" \
    "telegram-url"  "https://api.telegram.org/bot$K_TG/getMe" \
    "pwd-yaml"      $'service:\n  user: svc\n  pwd: "Winter2026Prod99"' \
    "pwd-yaml-bare" $'service:\n  pwd: Winter2026Prod99' \
    "pwd-single"    "db_pwd = 'Winter-Prod-Abc'" \
    "pwd-env"       'MYSQL_PWD=Winter2026Prod99' \
    "pwd-conn"      'Server=db;Uid=sa;Pwd=Winter2026Prod99;Database=x' \
    "pwd-slash"     '"pwd": "Win/ter2026/Prod"'
check_group SC-12 0 "ordinary text beside them passes" \
    "basic-words"   'Basic authentication is a simple scheme. Get a basic understanding first: basic configuration, basic requirements' \
    "basic-doc"     "Authorization-header: Basic $(b64 "username:password") and Basic $(b64 "user:pass")" \
    "basic-rfc"     "Authorization-header: Basic $(b64 "Aladdin:open sesame")" \
    "basic-text"    "Basic $(b64 "hello world, this is text")" \
    "number-text"   'at 1234567890:AAPL closed higher; id 12345:AAbcdef' \
    "pwd-folder"    'PWD=/home/me/project1' \
    "pwd-folder-w"  'pwd: "C:/Users/me/project1", OLDPWD=C:\Users\me\project1' \
    "pwd-folder-r"  '{"pwd": "packages/frontend"}' \
    "pwd-code"      'const pwd = process.cwd(); run({ pwd: currentDirectory, env })' \
    "pwd-type"      'interface Login { user: string; pwd: string | undefined }' \
    "pwd-example"   'pwd: "your-password-here"' \
    "pwd-shell"     'pwd=$(pwd); cd "$pwd"'

# SC-14, SC-15: a name in code is not a password (A421)
check_group SC-14 0 "a name in code without quotes passes" \
    "js-camel"      'const user = { name, password: hashedPassword, role }' \
    "py-argument"   'create_user(name, password=hashed_password, active=True)' \
    "java-field"    'Login password: userPassword; next' \
    "js-token"      'return fetch(url, { token: accessToken, retry })' \
    "py-token"      'session.renew(token=refresh_token, now=True)' \
    "py-key"        'api_key = settings_api_key' \
    "constant"      'connect({ password: DEFAULT_PASSWORD, secret: clientSecret })'
check_group SC-15 3 "a password without quotes is still blocked" \
    "two-words"     'password: SuperSecretPass' \
    "joined-words"  'password: trustno_one' \
    "monkey"        'password: SuperMonkey' \
    "monkey-low"    'password: bluemonkey' \
    "one-word"      'password: mypassword' \
    "underscore"    'password: __password' \
    "digit"         'password: w1nterPassword' \
    "digit-end"     'password: Winter2026Prod99' \
    "dot"           'run({ password: credentials.userPassword, x })' \
    "not-the-end"   'run({ password: userPasswordInput, x })' \
    "env-lower"     'DB_PASSWORD=prod_db_password' \
    "env-camel"     'DB_PASSWORD=MySecretPassword' \
    "env-key"       'API_KEY=my_secret_key_value' \
    "in-quotes"     'password: "hashedPassword"'

# SC-16, SC-17: a passphrase, a short password, and one given to a program (A423)
GIVEN="Winter""2026""Prod99"
check_group SC-16 3 "a password of several words, a short one and one given to a program are blocked" \
    "words-json"    '{"password": "my blue dog runs fast"}' \
    "words-yaml"    $'db:\n  password: \'seven wet cats sing 9 songs\'' \
    "phrase-words"  'passphrase = "correct horse battery staple"' \
    "phrase"        "passphrase = \"$GIVEN\"" \
    "phrase-bare"   "ssh_passphrase: $GIVEN" \
    "phrase-env"    "SSH_KEY_PASSPHRASE=$GIVEN" \
    "short"         'password = "hunter2"' \
    "short-sign"    'password = "abc123!"' \
    "short-json"    '{"user":"a","password":"abc12"}' \
    "short-bare"    'password: hunter2' \
    "short-env"     'DB_PASSWORD=abc123' \
    "option"        "mytool --password $GIVEN --host db.local" \
    "option-quoted" "mytool --db-password \"$GIVEN\"" \
    "option-list"   "run([\"x\", \"--password\", \"$GIVEN\"])" \
    "option-key"    "x --api-key $GIVEN" \
    "mysql"         "mysql -u root -p$GIVEN app" \
    "mysqldump"     "mysqldump -u root -p$GIVEN app > x.sql" \
    "sshpass"       "sshpass -p '$GIVEN' ssh a@b" \
    "curl-user"     "curl -u admin:$GIVEN https://example.com/api" \
    "curl-lines"    $'curl -X POST \\\n  -u "admin:letmeinnow" https://example.com' \
    "xml"           "<config><user>admin</user><password>$GIVEN</password></config>"
check_group SC-17 0 "what stands there in their place passes" \
    "sentence"      '{"password": "Enter your password", "b": {"password": "enter your password here"}}' \
    "sentence-2"    'password: "at least eight characters long please"' \
    "sentence-3"    '{"password": "Choose something strong here", "password": "parola utente"}' \
    "label"         '{"password": "Mot de passe", "passphrase": "the passphrase of the key"}' \
    "message"       '{"error_password": "three small words"}' \
    "code"          $'def f(passphrase: Optional[bytes] = None, password: str | None = None): self.passphrase = passphrase' \
    "asked-for"     'passphrase = ask_for_password "Passphrase:"' \
    "number"        $'password = 0x1000\npassword: 12345' \
    "filled-in"     $'password="%s1" password=\'{p1}\'\nWHERE password = :pass1 AND password = $123a' \
    "url"           'https://x.y/?password=abc123' \
    "option-none"   $'mytool --password <password>; x --password $DB_PASS1; y --password --other1x; --max-tokens 4096abc' \
    "ports"         $'docker run --name mysql -p3306:3306 mysql:8\nmysql -h db1 -P33060 -u root -p app_db1\ndocker run -u 1000:1000 x' \
    "curl-other"    $'curl -u user:pass https://x\ncurl -u "$USER:$PASS" https://x\ncurl -L https://a.b:8080/x1\ncurl -u admin:%DB_PASS% https://x\ncurl -u "admin:{password}" https://x' \
    "xml-other"     '<password>${env.PW1}</password><label for="password">Password 1</label><NextToken>abc123xyz789</NextToken><Password>string</Password><Password>Use 8 letters</Password>'

# SC-18, SC-19: eight more ways (A428)
SLACK_KEY="AbCdEfGhIjKl""MnOpQrStUvWx"
DISCORD_KEY="$(printf 'AbCdEf0123456789%.0s' 1 2 3 4)WxYz"
MAILGUN="key-""$(printf '0123456789abcdef%.0s' 1 2)"
check_group SC-18 3 "a password in Markdown, under pass or in another language, redis-cli, ENV, webhooks and a Mailgun key are blocked" \
    "md-ticks"      "- \`password\`: \"$GIVEN\"" \
    "md-bold"       "*   **password**: \"$GIVEN\"" \
    "md-letters"    '**password**: "SuperSecretPass"' \
    "md-colon-in"   "**Password:** $GIVEN" \
    "md-both"       "**API key**: \`$GIVEN\`" \
    "md-equals"     "\`DB_PASSWORD\` = \`$GIVEN\`" \
    "pass"          "pass = \"$GIVEN\"" \
    "pass-log"      "INFO auth failed user=admin pass=$GIVEN" \
    "pass-yaml"     $'smtp:\n  pass: '"$GIVEN" \
    "pass-js"       "auth: { user: 'me', pass: '$GIVEN' }" \
    "pass-before"   "smtp_pass: $GIVEN" \
    "pass-camel"    "smtpPass: '$GIVEN'" \
    "passcode"      "{\"user\":\"admin\",\"passcode\":\"$GIVEN\"}" \
    "german"        "# Datenbank Passwort: $GIVEN" \
    "spanish"       "# contraseña = \"$GIVEN\"" \
    "french"        "# mot de passe: \"$GIVEN\"" \
    "portuguese"    "senha: $GIVEN" \
    "polish"        "hasło: $GIVEN" \
    "russian"       "Пароль: $GIVEN" \
    "japanese"      "# パスワード = \"$GIVEN\"" \
    "chinese"       "密码：$GIVEN" \
    "korean"        "비밀번호: $GIVEN" \
    "redis"         "redis-cli -h db1 -a $GIVEN ping" \
    "redis-list"    "execFile(\"redis-cli\", [\"-a\", \"$GIVEN\", \"ping\"])" \
    "docker-env"    $'FROM x\nENV DB_PASSWORD '"$GIVEN"$'\nRUN y' \
    "slack"         "https://hooks.slack.com/services/T0123456789/B0123456789/$SLACK_KEY" \
    "discord"       "https://discord.com/api/webhooks/123456789012345678/$DISCORD_KEY" \
    "mailgun"       "KEY = \"$MAILGUN\""
check_group SC-19 0 "what stands there in their place passes" \
    "md-text"       $'- `password`: the password of the user\n- **secret**: a word of yours\n- `api_key`: Required. String' \
    "md-type"       $'| `password` | string | no |\n`password`: `string`, `pass_hash`: `varchar(255)`' \
    "md-variable"   $'**password**: `$DB_PASS1`, `password`: <password1>, **Token:** see https://example.com/a1' \
    "c-pointer"     'char *password = NULL; *token = next1(token);' \
    "pass-word"     $'if x: pass\ncompass: "north1east", bypass="abc12345", pass: true, {"pass": 12345678}' \
    "pass-steps"    $'first_pass: iteration1\nsecond pass: x264_main10\nrender_pass = "shadow_pass_01"\nrenderPass: "geometry2d"' \
    "pass-tests"    $'--- PASS: TestParse/sub1 (0.00s)\nPASS: case12 ok\n"pass": "All 12 tests passed"' \
    "pass-else"     $'pass: process.env.SMTP_PASS1\npass="$PASS1234" pass: "<password1>"\npass: #ff00aa11' \
    "words"         $'{"password": "Mot de passe"}\nPasswort: erforderlich\nsenha: string\ncontraseña: "obligatoria"' \
    "redis-none"    $'redis-cli -a $REDIS_PASS1 ping\nredis-cli --askpass -h abc123 ping' \
    "docker-other"  $'ENV PASSWORD_FILE /run/secrets/db1\nENV DB_PASSWORD $PW1\nENV TOKEN_TTL 3600s1' \
    "webhook-doc"   "https://hooks.slack.com/services/T00000000/B00000000/$(printf 'X%.0s' $(seq 24)) https://hooks.slack.com/services/YOUR/WEBHOOK/URL https://discord.com/api/webhooks/WEBHOOK_ID/WEBHOOK_TOKEN" \
    "mailgun-doc"   "key-$(printf 'x%.0s' $(seq 32)) key-$(printf '0%.0s' $(seq 32)) mon""$MAILGUN"

# SC-21, SC-22: three harmless texts, and what is near them (A430)
check_group SC-21 0 "the example address, a label in another language and \"as Bearer\" pass" \
    "address-code"  'DATABASE_URL = os.environ.get("DATABASE_URL", "postgres://user:pass@localhost:5432/mydb")' \
    "address-bare"  $'DB=postgresql://user:pass@localhost/mydb\nredis://user:pass@localhost:6379/0\nmysql://user:pass@localhost' \
    "address-password" $'DB=postgresql://user:password@localhost:5432/mydb\nmysql://user:password@localhost' \
    "address-md"    'Set it to `mongodb://user:pass@localhost:27017/app`, or (postgres://user:pass@localhost/a).' \
    "label-es"      '"es": {"password": "introduce tu nueva clave", "passphrase": "repite la clave otra vez"}' \
    "label-de"      '"de": {"password": "bitte neues kennwort eingeben"}' \
    "label-pt-it"   $'password: "digite sua nova senha"\npassword: "inserisci la tua chiave"' \
    "label-nl"      "password: 'voer je nieuwe wachtwoord in'" \
    "bearer-doc"    'The token is sent as Bearer in the header. It goes as a Bearer token with each request, as `Bearer` or as Bearer.' \
    "bearer-line"   $'sent as Bearer\nauthentication, see RFC 6750 and https://example.com/docs/v2/oauth20' \
    "bearer-token"  $'# Bearer Authentication\n\nEach request needs a Bearer token. Bearer tokens end after an hour; the Bearer scheme is RFC 6750.\nBearer token: the one you got when you signed in.' \
    "bearer-code"   'description: Bearer token for the shop, // checks the bearer token, "Bearer authorization", (bearer auth)'
check_group SC-22 3 "what is near them is still blocked" \
    "password"      'postgres://user:hunter2@localhost:5432/mydb' \
    "account"       'postgres://admin:pass@localhost:5432/mydb' \
    "password-word" 'postgres://user:passwords@localhost/mydb postgres://root:password@localhost/mydb' \
    "password-far"  'postgres://user:password@db1.example.com/mydb' \
    "machine"       'postgres://user:pass@db1.example.com/mydb' \
    "machine-like"  'postgres://user:pass@localhost.example.com/mydb' \
    "asked"         'postgres://user:pass@localhost/mydb?sslpassword=abcdefgh' \
    "second"        '"postgres://user:pass@localhost/a","redis://:hunter2@db1:6379"' \
    "second-short"  'postgres://user:pass@localhost/a,redis://:abc@db1' \
    "web"           'https://user:pass@localhost:5432/x,https://me:hunter2@example.com' \
    "phrase"        '{"password": "tu casa es muy azul"}' \
    "phrase-word"   '{"password": "mi clave es perro azul"}' \
    "phrase-asks"   '{"password": "introduce tres gatos negros"}' \
    "phrase-digit"  '{"password": "introduce tu nueva clave 4711"}' \
    "label-equals"  'password = "introduce tu nueva clave"' \
    "bearer"        'sent as Bearer 9f8e7d6c5b4a32109876' \
    "bearer-word"   'sent as Bearer opensesame' \
    "bearer-upper"  'sent as Bearer SuperSecret' \
    "bearer-header" 'Authorization: Bearer in' \
    "bearer-after"  'sent as Bearer token 9f8e7d6c5b4a32109876' \
    "bearer-below"  $'sent as Bearer in the header:\n\n  9f8e7d6c5b4a32109876' \
    "bearer-before" 'live_9f8e7d6c5b4a32109876 is sent as Bearer in the header' \
    "bearer-other"  'it was Bearer in the header' \
    "bearer-as-header" 'Authorization: Bearer token' \
    "bearer-in-code" 'req.setHeader("Authorization", "Bearer token")' \
    "bearer-map"    "headers['Authorization'] = 'Bearer token'" \
    "bearer-given"  'The Bearer token: hunter2, is for the shop' \
    "bearer-given-word" $'Bearer token: opensesame\nThe next line' \
    "bearer-given-as" 'sent as Bearer token = "opensesame"' \
    "bearer-token-near" $'Use this Bearer token:\n\n  9f8e7d6c5b4a32109876' \
    "bearer-big"    'a Bearer TOKEN'

# SC-23, SC-24: the name on one line and the value on the next (A430)
check_group SC-23 3 "a password whose name is on the line before it is blocked" \
    "k8s"           $'env:\n  - name: DB_PASSWORD\n    value: '"$GIVEN" \
    "k8s-quoted"    $'env:\n  - name: "DB_PASSWORD"\n    value: "'"$GIVEN"'"' \
    "k8s-words"     $'  - name: POSTGRES_PASSWORD\n    value: "SuperSecretPass"' \
    "k8s-letters"   $'  - name: DB_PASS\n    value: SuperSecretPass' \
    "k8s-short"     $'  - name: MYSQL_ROOT_PASSWORD\n    value: hunter2' \
    "k8s-key"       $'- name: app.api-key\n  value: '"'$GIVEN'" \
    "k8s-comment"   $'- name: JWT_SECRET   # for the login\n  value: '"$GIVEN"'  # change it' \
    "k8s-windows"   $'- name: DB_PASSWORD\r\n  value: '"$GIVEN"$'\r\n- name: X' \
    "json"          "{\"name\": \"DB_PASSWORD\", \"value\": \"$GIVEN\"}" \
    "json-lines"    $'{\n  "Name": "AUTH_TOKEN",\n  "Value": "'"$GIVEN"$'"\n}' \
    "json-key"      "{\"key\":\"client_secret\",\"value\":\"$GIVEN\"}" \
    "terraform"     $'set {\n  name  = "auth.password"\n  value = "'"$GIVEN"$'"\n}'
check_group SC-24 0 "what stands there in their place passes" \
    "reference"     $'- name: DB_PASSWORD\n  valueFrom:\n    secretKeyRef:\n      name: db-secret1\n      key: password' \
    "template"      $'- name: DB_PASSWORD\n  value: $(DB_PASS1)\n- name: DB_PASSWORD\n  value: "${DB_PASS1}"\n- name: API_KEY\n  value: {{ .Values.apiKey1 }}\n- name: API_KEY\n  value: "{{ .Values.apiKey1 }}"\n- name: API_KEY\n  value: "{{.Values.apiKey1}}"\n- name: DB_PASSWORD\n  value: "%DB_PASS1%"\n- name: DB_PASSWORD\n  value: *password1' \
    "switch"        $'- name: ALLOW_EMPTY_PASSWORD\n  value: "yes"\n- name: USE_TOKEN\n  value: "true"\n- name: PRINT_TOKEN\n  value: disabled' \
    "number"        $'- name: MAX_TOKEN\n  value: "1234567890"\n- name: MAX_TOKEN\n  value: 1234567890' \
    "placeholder"   $'- name: DB_PASSWORD\n  value: changeme\n- name: API_KEY\n  value: "your-api-key1"\n- name: DB_PASSWORD\n  value: <password1>' \
    "file"          $'- name: DB_PASSWORD_FILE\n  value: run_secrets_db1\n- name: JWT_SECRET\n  value: /run/secrets/jwt1' \
    "form-code"     $'fields = [{ name: "password", value: form.password1 }, { name: \'token\', value: accessToken }, {name: "password", value: ""}, {name: PASSWORD, value: userPassword }]' \
    "form-label"    $'{"key": "password", "value": "Password"}, {"key": "password", "value": "Enter your password"}, {"key": "password", "value": "Kennwort"}' \
    "short-token"   $'- name: sort_token\n  value: page1x' \
    "other-name"    $'- name: LOG_LEVEL1\n  value: abcdef123456\n- name: TOKENIZER\n  value: abcdef123456\n- name: password\n- name: REGION\n  value: eu1central2x' \
    "far"           $'- name: DB_PASSWORD\n\n\n\nvalue: abcdef123456'

# SC-20: as it lies on the disk. The program is plain; its comment is not.
bad20=""; mkdir -p "$W/pii"
printf '{"mode":"enforce","code_quality":{"no_pii":{"enabled":true,"level":"hard"}}}\n' > "$W/pii/govern.json"
run_wide() {   # run_wide ENCODING TEXT [FOLDER]
    python3 - "$1" "$2" > "$W/${3:-.}/t.naab" <<'PY'
import sys
encoding, text = sys.argv[1:]
text = text.encode() if encoding == "plain" else text.replace("\\0", "\0").encode(encoding)
sys.stdout.buffer.write(b"/*\n" + text + b"\n*/\nmain {\n  print(1)\n}\n")
PY
    OUT="$(cd "$W/${3:-.}" && timeout 30 "$NAAB" run t.naab 2>&1)"; RC=$?
}
wide20() {   # wide20 WHAT WANT RULE ENCODING TEXT [FOLDER]
    run_wide "${@:4}"; { [ "$RC" = "$2" ] && { [ "$2" = 0 ] || grep -q "$3" <<<"$OUT"; }; } || bad20="$bad20 [$4 $1:$RC]"
}
SSN="123-45""-6789"
for enc in utf-16-le utf-16-be utf-32-le; do
    wide20 password 3 no_secrets $enc "password = \"$GIVEN\""
    wide20 "key in two parts" 3 no_secrets $enc "k = \"${K_AIZA:0:16}\" + \"${K_AIZA:16}\""
    wide20 "c: label" 0 "" $enc '{"password": "Enter your password"}'
    wide20 "a person's number" 3 no_pii $enc "ssn $SSN" pii
    wide20 "c: another number" 0 "" $enc "ssn 12-345-6789" pii
done
# A NUL between two things, where taking it out makes one of them: both were found before
wide20 "a number before a NUL" 3 no_pii utf-8 "$SSN\\07" pii
wide20 "a key after a NUL" 3 no_secrets utf-8 "abc\\0$MAILGUN"
if [ -z "$bad20" ]; then pass SC-20 "a password, a key and a person's number in UTF-16 and UTF-32 are blocked, and what looks like one is not"
else fail SC-20 "a text with a NUL beside each letter:$bad20" "$OUT"; fi

# SC-13: where it is
bad_at=""
K_PWD="Winter""2026""Prod99"
where() { grep -oE "line [0-9]+: |\(line [0-9]+ of this text\)" <<<"$OUT" | head -1; }
run_raw_naab $'// one\n// two\n/*\npassword = "'"$K_PWD"$'"\n*/\nmain { print(1) }'
[ "$RC/$(where)" = "3/line 4: " ] || bad_at="$bad_at [a line that starts with it: $RC, $(where)]"
run_raw_naab $'// one\nmain {\n    let a = 1\n    let k = "'"${K_AIZA:0:16}"$'"\n    let b = 2\n}'
[ "$RC" = 0 ] || bad_at="$bad_at [c: half a key: $RC]"
run_raw_naab $'// one\nmain {\n    let a = "x" +\n        "y"\n    let k = "'"${K_AIZA:0:16}"$'" +\n        "'"${K_AIZA:16}"$'"\n}'
[ "$RC/$(where)" = "3/line 5: " ] || bad_at="$bad_at [a key over two lines: $RC, $(where)]"
if mkdir -p "$W/at" "$W/at_stub" && start_stub "$W/mt_fixture.json" "$W/at_stub"; then
    sed "s|http://127.0.0.1:[0-9]*|http://127.0.0.1:$STUB_PORT|; s|\"hard\"|\"detect\"|" "$W/mt/govern.json" > "$W/at/govern.json"
    cat > "$W/at/t.naab" <<NAAB
use agent
main {
  let h = agent.create("qa")
  let key = "Winter" + string(2026) + "Prod99"
  for text in ["one\ntwo\npassword: " + key + "\nfour", "password: " + key, "one\ntwo"] {
    try { agent.send(h, text)  print("SENT") } catch (e) { print("HELD " + string(e)) }
  }
}
NAAB
    OUT="$(cd "$W/at" && GEMINI_API_KEY=stub timeout 30 "$NAAB" run t.naab 2>/dev/null)"; RC=$?; stop_stub
    at="$RC/$(grep -cE '^HELD|^Error|Governance error: Secret' <<<"$OUT")/$(where)/$(grep -c 'of this text' <<<"$OUT")/$(grep -c '^SENT' <<<"$OUT")"
    grep -qF "$K_PWD" <<<"$OUT" && at="$at, and the value is shown"
    [ "$at" = "0/2/(line 3 of this text)/1/1" ] || bad_at="$bad_at [a message: $at]"
else skip SC-13b "the stand-in model did not start: a message is not measured"; fi
if [ -z "$bad_at" ]; then pass SC-13 "the refusal names the line, in a program and in a message, and not the value"
else fail SC-13 "the line:$bad_at" "$OUT"; fi

# SC-09: ReDoS & performance on 200 KB adversarial input
python3 - "$W/redos.naab" <<'PY'
import sys
with open(sys.argv[1], "w", encoding="utf-8") as f:
    f.write("main {\n")
    f.write('  let a = "-----BEGIN RSA PRIVATE KEY ' + ('A' * 50000) + '"\n')
    f.write('  let b = "' + ('a' * 1000 + ' ') * 100 + '"\n')
    f.write('  let c = "eyJ' + ('a' * 50000) + '"\n')
    f.write('  print("PERF_OK")\n}\n')
PY
t0=$(python3 -c 'import time; print(int(time.time()*1000))')
perf_out="$(cd "$W" && timeout 15 "$NAAB" run redos.naab 2>&1)"; perf_rc=$?
t1=$(python3 -c 'import time; print(int(time.time()*1000))')
elapsed_ms=$((t1 - t0))
if [ "$perf_rc" = "0" ] && grep -q "PERF_OK" <<<"$perf_out" && [ "$elapsed_ms" -lt 5000 ]; then
    pass SC-09 "200 KB adversarial scan completed cleanly in ${elapsed_ms}ms (rc=0)"
else
    fail SC-09 "200 KB adversarial scan failed (rc=$perf_rc, ${elapsed_ms}ms)" "$perf_out"
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" -eq 0 ]
