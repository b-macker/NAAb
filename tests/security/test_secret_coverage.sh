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
#   SC-09   ReDoS & performance: 200 KB adversarial input finishes cleanly in < 5s (rc=0)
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
