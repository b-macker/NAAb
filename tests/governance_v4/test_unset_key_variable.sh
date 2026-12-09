#!/usr/bin/env bash
# ============================================================
# test_unset_key_variable.sh -- govern.json asks for keyed evidence through a
# variable that is not set (A239, Bundle 22 PR 1)
#
# A key setting (`telemetry.tamper_evidence.hmac_key_env`,
# `audit.tamper_evidence.hmac_key_env`, `audit.provenance.signing_key_env`)
# names an environment variable. When the variable was not set the engine
# left the key empty and wrote the evidence unkeyed or unsigned without a
# word. The owner's decision of 2026-11-28: under enforce the run is refused
# before anything runs (exit 4), naming the setting and not the variable; in
# audit and off, one warning.
#
#   UK-00  CONTROL: the variable set -> the run runs and writes its chain
#   UK-01  telemetry chain key unset, enforce -> exit 4, the setting named,
#          the program does not run, no telemetry is written
#   UK-02  audit chain key unset, enforce -> exit 4, the setting named
#   UK-03  signing key unset with sign_records on, enforce -> exit 4
#   UK-04  a variable set to the empty string counts as unset -> exit 4
#   UK-05  the refusal names neither the variable nor a value
#   UK-06  mode audit -> the program runs, one warning naming the setting
#   UK-07  --env raises the mode to enforce -> exit 4
#   UK-08  --lint-only is refused too (it writes the chain)
#   UK-09  CONTROL: the feature off (tamper evidence disabled) -> runs, no word
#   UK-10  CONTROL: a literal key beside the unset variable -> runs, no word
#   UK-11  CONTROL: sign_records off with the signing variable unset -> runs
#   UK-12  the webhook credential (`telemetry.webhook_auth_env`) unset, enforce
#          -> exit 4, the setting named, nothing run or written (Bundle 22
#          PR 2, the owner's decision of 2026-12-09: the webhook was posted
#          with no credential and no word)
#   UK-12c CONTROL: the same config with the variable set -> runs
#   UK-13  CONTROL: a literal webhook_auth_header beside the unset variable
#   UK-14  CONTROL: no webhook_url -> the credential is not needed
#   UK-15  the webhook credential unset under audit -> runs, one warning
#   UK-16  CONTROL: telemetry off -> nothing is posted, nothing refused
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   M-U1  the run check removed (main.cpp)                    -> UK-01..UK-08 red
#   M-U2  the warning branch removed                          -> UK-06 red
#   M-U3  the telemetry feature-on condition dropped          -> UK-09 red
#   M-U4  the literal-key condition dropped                   -> UK-10 red
#   M-U5  "enforced" from the file's mode only (no --env)     -> UK-07 red
#   M-U6  an empty variable read as set (telemetry)           -> UK-04 red
#   M-U7  the webhook line removed (unsetKeyVariableSettings)  -> UK-12, UK-15 red
#   M-U8  its literal-header condition dropped                -> UK-13 red
#   M-U9  its webhook_url condition dropped                   -> UK-14 red
#   M-U10 its telemetry-on condition dropped                  -> UK-16 red
# Not mutated: the audit and signing feature conditions (UK-11 is their
# control: sign_records off must refuse nothing).
# On master (62ed81e8) UK-01..UK-08 are red; the controls pass there. On
# master e63bc607 UK-12 and UK-15 are red (the webhook arms); their controls
# pass there.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_unsetkey_XXXXXX")
trap 'rm -rf "$TEST_TMP"' EXIT

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { local d="${3:-}"; d="${d//$'\r'/\\r}"; FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${d:+ -- $d}"; }

echo "=== test_unset_key_variable.sh ==="
[ -x "$NAAB" ] || { echo "  UNMEASURABLE: naab-lang not built"; exit 1; }

VAR=NAAB_UK_TEST_KEY_VARIABLE
unset "$VAR"
PROG=$'main {\n    print("PROGRAM_RAN")\n}\n'

# cfg DIR MODE SECTIONS: a project with the given evidence sections.
cfg() {
    mkdir -p "$1"
    printf '{"version": "4.0", "mode": "%s", "security": {"sandbox_level": "elevated"}%s}\n' "$2" "$3" > "$1/govern.json"
    printf '%s' "$PROG" > "$1/t.naab"
}
TEL_KEYED=', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true, "hmac_key_env": "'$VAR'"}}'
AUD_KEYED=', "audit": {"level": "basic", "output_file": "audit.jsonl", "tamper_evidence": {"enabled": true, "hmac_key_env": "'$VAR'"}}'
SIGN_KEYED=', "audit": {"level": "basic", "output_file": "audit.jsonl", "provenance": {"enabled": true, "record_attestations": true, "sign_records": true, "signing_key_env": "'$VAR'"}}'
# run DIR [ARGS...]: RC and OUT (stdout and stderr).
run() { local d="$1"; shift; RC=0; OUT=$(cd "$d" && timeout 60s "$NAAB" run "$@" t.naab 2>&1) || RC=$?; }
ran() { grep -qx 'PROGRAM_RAN' <<<"$OUT"; }
names() { grep -qF "$1" <<<"$OUT"; }

# ---- UK-00 ------------------------------------------------------------------------
D="$TEST_TMP/uk00"; cfg "$D" enforce "$TEL_KEYED"
RC=0; OUT=$(cd "$D" && NAAB_UK_TEST_KEY_VARIABLE="k-$RANDOM-$RANDOM" timeout 60s "$NAAB" run t.naab 2>&1) || RC=$?
if [ "$RC" = 0 ] && ran && [ -s "$D/tele.jsonl" ]; then
    pass UK-00 "CONTROL: with the variable set the run runs and writes its chain"
else
    fail UK-00 "the keyed config does not run with its key; nothing below can be read" "rc=$RC"
    echo "Result: $PASS passed, $FAIL failed"; exit 1
fi

# ---- UK-01 ------------------------------------------------------------------------
D="$TEST_TMP/uk01"; cfg "$D" enforce "$TEL_KEYED"; run "$D"
if [ "$RC" = 4 ] && ! ran && names "telemetry.tamper_evidence.hmac_key_env" && [ ! -e "$D/tele.jsonl" ]; then
    pass UK-01 "the telemetry chain's key unset under enforce: refused before anything runs or is written"
else
    fail UK-01 "an unset chain key did not refuse the run" "rc=$RC ran=$(ran && echo y || echo n) tele=$([ -e "$D/tele.jsonl" ] && echo written || echo none)"
fi
UK01_OUT="$OUT"

# ---- UK-02 / UK-03 ----------------------------------------------------------------
D="$TEST_TMP/uk02"; cfg "$D" enforce "$AUD_KEYED"; run "$D"
if [ "$RC" = 4 ] && ! ran && names "audit.tamper_evidence.hmac_key_env"; then
    pass UK-02 "the audit chain's key unset under enforce: refused"
else
    fail UK-02 "an unset audit chain key did not refuse the run" "rc=$RC"
fi
D="$TEST_TMP/uk03"; cfg "$D" enforce "$SIGN_KEYED"; run "$D"
if [ "$RC" = 4 ] && ! ran && names "audit.provenance.signing_key_env"; then
    pass UK-03 "the signing key unset with sign_records on, under enforce: refused"
else
    fail UK-03 "an unset signing key did not refuse the run" "rc=$RC"
fi

# ---- UK-04: an empty variable ------------------------------------------------------
D="$TEST_TMP/uk04"; cfg "$D" enforce "$TEL_KEYED"
RC=0; OUT=$(cd "$D" && NAAB_UK_TEST_KEY_VARIABLE="" timeout 60s "$NAAB" run t.naab 2>&1) || RC=$?
if [ "$RC" = 4 ] && ! ran; then
    pass UK-04 "a variable set to the empty string is no key: refused"
else
    fail UK-04 "an empty key variable was taken as a key" "rc=$RC"
fi

# ---- UK-05: what the refusal does not say -------------------------------------------
if grep -q "Nothing was run" <<<"$UK01_OUT" && ! grep -qF "$VAR" <<<"$UK01_OUT"; then
    pass UK-05 "the refusal names the setting, never the variable"
else
    fail UK-05 "the refusal names the variable, or is not the A239 refusal" "$(grep -m2 -F -e "$VAR" -e 'Nothing was run' <<<"$UK01_OUT" | tr '\n' '|')"
fi

# ---- UK-06: audit warns ------------------------------------------------------------
D="$TEST_TMP/uk06"; cfg "$D" audit "$TEL_KEYED"; run "$D"
NW=$(grep -c 'names a variable that is not set' <<<"$OUT")
if [ "$RC" = 0 ] && ran && [ "$NW" = 1 ] && names "telemetry.tamper_evidence.hmac_key_env" && ! names "$VAR"; then
    pass UK-06 "under audit the program runs, with one warning naming the setting"
else
    fail UK-06 "audit mode did not warn once, or did not run" "rc=$RC warnings=$NW"
fi

# ---- UK-07: --env raises the mode --------------------------------------------------
D="$TEST_TMP/uk07"
mkdir -p "$D"
printf '{"version": "4.0", "mode": "audit", "security": {"sandbox_level": "elevated"}%s, "environments": {"prod": {"mode": "enforce"}}}\n' "$TEL_KEYED" > "$D/govern.json"
printf '%s' "$PROG" > "$D/t.naab"
run "$D" --env prod
if [ "$RC" = 4 ] && ! ran; then
    pass UK-07 "an environment that raises the mode to enforce refuses the run"
else
    fail UK-07 "the mode was judged from the file alone" "rc=$RC"
fi

# ---- UK-08: --lint-only -----------------------------------------------------------
D="$TEST_TMP/uk08"; cfg "$D" enforce "$TEL_KEYED"; run "$D" --lint-only
if [ "$RC" = 4 ] && [ ! -e "$D/tele.jsonl" ]; then
    pass UK-08 "--lint-only is refused as well (it writes the chain)"
else
    fail UK-08 "--lint-only wrote unkeyed evidence" "rc=$RC tele=$([ -e "$D/tele.jsonl" ] && echo written || echo none)"
fi

# ---- UK-09..UK-11: controls -------------------------------------------------------
D="$TEST_TMP/uk09"; cfg "$D" enforce ', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": false, "hmac_key_env": "'$VAR'"}}'; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-09 "CONTROL: a key setting whose feature is off refuses nothing and says nothing"
else
    fail UK-09 "an unused key setting refused or warned" "rc=$RC"
fi
D="$TEST_TMP/uk10"; cfg "$D" enforce ', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "tamper_evidence": {"enabled": true, "hmac_key": "literal-key-uk10", "hmac_key_env": "'$VAR'"}}'; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-10 "CONTROL: a literal key covers an unset variable"
else
    fail UK-10 "a config with a key was refused" "rc=$RC"
fi
D="$TEST_TMP/uk11"; cfg "$D" enforce ', "audit": {"level": "basic", "output_file": "audit.jsonl", "provenance": {"enabled": true, "sign_records": false, "signing_key_env": "'$VAR'"}}'; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-11 "CONTROL: with sign_records off the signing variable is not needed"
else
    fail UK-11 "an unused signing setting refused or warned" "rc=$RC"
fi

# ---- UK-12..UK-16: the webhook's credential ---------------------------------------
# The webhook is a closed loopback port, so a run that does post fails fast and
# the drain gives up at once: no arm waits on the network.
hook() {   # hook EXTRA: the telemetry section with a webhook, EXTRA inside it
    printf ', "telemetry": {"enabled": %s, "output_file": "tele.jsonl", "webhook_url": "http://127.0.0.1:9/hook", "forward_timeout_ms": 200, "forward_retry_count": 0, "forward_shutdown_drain_ms": 200%s}' "${2:-true}" "$1"
}
D="$TEST_TMP/uk12"; cfg "$D" enforce "$(hook ', "webhook_auth_env": "'$VAR'"')"; run "$D"
if [ "$RC" = 4 ] && ! ran && names 'telemetry.webhook_auth_env' && [ ! -e "$D/tele.jsonl" ] \
        && ! grep -qF "$VAR" <<<"$OUT"; then
    pass UK-12 "the webhook credential unset under enforce: refused, the setting named, nothing written"
else
    fail UK-12 "an unset webhook credential did not refuse the run" "rc=$RC ran=$(ran && echo y || echo n)"
fi
D="$TEST_TMP/uk12c"; cfg "$D" enforce "$(hook ', "webhook_auth_env": "'$VAR'"')"
RC=0; OUT=$(cd "$D" && env "$VAR=Bearer uk12c-credential" timeout 60s "$NAAB" run t.naab 2>&1) || RC=$?
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-12c "CONTROL: with the variable set the same config runs"
else
    fail UK-12c "the webhook config does not run with its credential; UK-12 cannot be read" "rc=$RC"
fi
D="$TEST_TMP/uk13"; cfg "$D" enforce "$(hook ', "webhook_auth_header": "Bearer uk13-literal", "webhook_auth_env": "'$VAR'"')"; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-13 "CONTROL: a literal webhook header covers the unset variable"
else
    fail UK-13 "a webhook with a literal credential was refused" "rc=$RC"
fi
D="$TEST_TMP/uk14"; cfg "$D" enforce ', "telemetry": {"enabled": true, "output_file": "tele.jsonl", "webhook_auth_env": "'$VAR'"}'; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-14 "CONTROL: with no webhook the credential is not needed"
else
    fail UK-14 "a credential with no webhook refused or warned" "rc=$RC"
fi
D="$TEST_TMP/uk15"; cfg "$D" audit "$(hook ', "webhook_auth_env": "'$VAR'"')"; run "$D"
NW=$(grep -c 'is not set' <<<"$OUT")
if [ "$RC" = 0 ] && ran && [ "$NW" = 1 ] && names 'telemetry.webhook_auth_env'; then
    pass UK-15 "under audit the run posts without a credential and says so once"
else
    fail UK-15 "audit mode did not warn about the webhook credential" "rc=$RC warnings=$NW"
fi
D="$TEST_TMP/uk16"; cfg "$D" enforce "$(hook ', "webhook_auth_env": "'$VAR'"' false)"; run "$D"
if [ "$RC" = 0 ] && ran && ! names 'not set'; then
    pass UK-16 "CONTROL: with telemetry off nothing is posted and nothing refused"
else
    fail UK-16 "a webhook that posts nothing refused or warned" "rc=$RC"
fi

echo ""
echo "Result: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
