#!/usr/bin/env bash
# ============================================================
# test_config_text_extends.sh -- a config that names a parent is never loaded
# without its parent's rules (A367)
#
# THE FAILURE THIS CATCHES
#
# `extends` names a parent file whose rules hold in the child. Two routes read
# a config and dropped the parent without a word (observed on b739d5ea): a
# config given as TEXT (`naab-gov check --config-string`, libnaab-governance's
# load_config_string, every language binding), which has no folder to look in;
# and `extends` written in any type but a string, from a file too. The Python
# binding's fallback mode, used where the shared library cannot be loaded, read
# the FILE itself and passed its text on, so load_config("govern.json") lost
# the parent as well.
#
# The probe is a Python call the parent bans; a verdict is naab-gov's exit
# status (3 refused by a rule, 0 allowed, 4 the config was refused).
#
#   TE-00  CONTROL: from a file, the parent's ban holds in the child (3), and
#          the same call is allowed under a config with no parent (0)
#   TE-01  as text, a config with extends is refused (4), saying why
#   TE-02  CONTROL: as text, the parent's own rules refuse the call (3), and a
#          config with no extends still loads and allows it (0)
#   TE-03  extends as a list, an object or a number refuses the file (4),
#          naming the key, for naab-gov and for a run
#   TE-04  CONTROL: null and "" name no parent, in a file and as text (0)
#   TE-05  the Python binding without the library: load_config(path) and
#          discover_config(dir) hold the parent's ban
#   TE-06  ... load_config_dict() and load_config_string() with extends raise,
#          and a config that was loaded before stays in force
#   TE-07  CONTROL: ... a dict with no extends loads, bans and allows
#   TE-08  ... a file changed after it was signed is refused, as the library
#          refuses it; the same file signed loads
#
# The C API's half (the message, and the config loaded before it kept) is
# tests/api/test_governance_c_api.c, test_config_string_extends.
#
# Kill table (each mutant built and run, 2026-12-26):
#   text with extends loads again                   TE-01 TE-06
#   extends of another type is dropped again        TE-03
#   null refused like the other types               TE-04
#   "" refused as text                              TE-04
#   the binding passes a file's text on             TE-05 TE-06 TE-07 TE-08
#   the binding does not try the config it is given TE-06 TE-07
#   the binding forgets the config loaded before    TE-06 TE-07
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
GOV="${NAAB_GOV:-$REPO/build/naab-gov}"
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

echo "=== a config that names a parent is not loaded without it (A367) ==="
if [ ! -x "$GOV" ] && [ ! -x "$GOV.exe" ]; then
    unm TE-00 "naab-gov not built (make naab-gov) -- UNMEASURABLE, not a pass"
    echo "=== Results: 0 passed, 0 failed, 1 unmeasurable ==="; exit 1
fi
[ -x "$GOV.exe" ] && GOV="$GOV.exe"
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-te-XXXXXX")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
trap 'rm -rf "$W"' EXIT
cd "$W" || exit 1

HEAD='"version":"5.0","mode":"enforce"'
BAN='"languages":{"per_language":{"python":{"banned_functions":["frobnicate("]}}}'
mkdir child list none
printf '{%s,%s}' "$HEAD" "$BAN" > child/parent.json
printf '{%s,"extends":"./parent.json"}' "$HEAD" > child/govern.json
printf '{%s}' "$HEAD" > none/govern.json

# check ARGS... -> OUT, RC: the banned call under that config
check() { OUT="$(printf 'frobnicate(1)\n' | "$GOV" check --language python "$@" 2>&1)"; RC=$?; }

check --config child/govern.json; a=$RC; ban="$OUT"
check --config none/govern.json; b=$RC
if [ "$a" = 3 ] && grep -q frobnicate <<<"$ban" && [ "$b" = 0 ]; then
    pass TE-00 "control: from a file the parent's ban holds, and without a parent the call is allowed"
else fail TE-00 "the probe does not tell the two apart" "child $a, no parent $b"; fi

check --config-string "$(cat child/govern.json)"
if [ "$RC" = 4 ] && grep -q '"extends" cannot be used in a config given as text' <<<"$OUT"; then
    pass TE-01 "as text, a config with extends is refused, saying why"
else fail TE-01 "a parent's rules were dropped" "exit $RC: $OUT"; fi

check --config-string "$(cat child/parent.json)"; a=$RC
check --config-string "$(cat none/govern.json)"; b=$RC
if [ "$a" = 3 ] && [ "$b" = 0 ]; then pass TE-02 "control: text with no extends loads, and its own rules hold"
else fail TE-02 "text configs no longer load" "with the ban $a, without $b"; fi

cp child/parent.json list/
printf 'main { print("RAN") }\n' > list/p.naab; cp list/p.naab child/
bad=""
for v in '["./parent.json"]' '{"path":"./parent.json"}' 5 true; do
    printf '{%s,"extends":%s}' "$HEAD" "$v" > list/govern.json
    check --config list/govern.json
    { [ "$RC" = 4 ] && grep -q '"extends" must be one path, as a string' <<<"$OUT"; } || bad="$bad naab-gov:$v:$RC"
    OUT="$(timeout 60 "$NAAB" run list/p.naab 2>&1)"; RC=$?
    { [ "$RC" = 4 ] && ! grep -q '^RAN' <<<"$OUT"; } || bad="$bad run:$v:$RC"
done
OUT="$(timeout 60 "$NAAB" run child/p.naab 2>&1)"; RC=$?
if [ "$RC" != 0 ] || ! grep -q '^RAN' <<<"$OUT"; then unm TE-03 "a run under the string form does not work, so the refusals prove nothing: exit $RC"
elif [ -z "$bad" ]; then pass TE-03 "extends as a list, an object, a number or true refuses the file, and a string runs"
else fail TE-03 "a parent named in another type was dropped" "$bad"; fi

bad=""
for v in null '""'; do
    printf '{%s,"extends":%s}' "$HEAD" "$v" > list/govern.json
    check --config list/govern.json; [ "$RC" = 0 ] || bad="$bad file:$v:$RC"
    check --config-string "$(cat list/govern.json)"; [ "$RC" = 0 ] || bad="$bad text:$v:$RC"
done
if [ -z "$bad" ]; then pass TE-04 "control: null and \"\" name no parent, and load"
else fail TE-04 "a config that names no parent was refused" "$bad"; fi

# --- the Python binding where libnaab-governance cannot be loaded -----------
cat > bind.py <<'PY'
import json, os, sys
sys.path.insert(0, sys.argv[1])
from bindings.python.naab_governance import GovernanceEngine
CALL = "frobnicate(1)\n"
text = open("child/govern.json").read()
own = open("child/parent.json").read()

def engine():
    e = GovernanceEngine(lib_path=os.path.join(os.getcwd(), "no-such-library"))
    assert e._subprocess_mode
    return e

def raises(f, arg):
    try:
        f(arg)
    except RuntimeError as err:
        return "raised" if "extends" in str(err) else "raised for another reason: %s" % err
    return "loaded"

def say(name, value):
    sys.stdout.write("%s=%s\n" % (name, value))

e = engine(); e.load_config("child/govern.json"); say("path", e.scan("python", CALL)["blocked"])
os.makedirs("child/sub", exist_ok=True)
e = engine(); e.discover_config("child/sub"); say("discover", e.scan("python", CALL)["blocked"])
e = engine(); e.load_config_string(own)
say("dict", raises(e.load_config_dict, json.loads(text)))
say("string", raises(e.load_config_string, text))
say("kept", e.scan("python", CALL)["blocked"])
e = engine(); say("fresh", "%s,%s" % (raises(e.load_config_string, text), e.is_active))
e = engine(); e.load_config_dict(json.loads(own)); say("own", e.scan("python", CALL)["blocked"])
e = engine(); e.load_config_dict(json.load(open("none/govern.json"))); say("none", e.scan("python", CALL)["blocked"])
PY
if ! command -v python3 >/dev/null; then
    for i in TE-05 TE-06 TE-07 TE-08; do unm $i "no python3 here"; done
else
    export NAAB_GOV_BIN="$GOV"
    R="$(python3 bind.py "$REPO" 2>&1 | tr -d '\r')"
    got() { sed -n "s/^$1=//p" <<<"$R"; }
    if [ "$(got path)$(got discover)" = TrueTrue ]; then pass TE-05 "the binding without its library: a file loaded by path or found keeps the parent's ban"
    else fail TE-05 "the binding's fallback lost the parent's rules" "$R"; fi
    if [ "$(got dict),$(got string),$(got kept),$(got fresh)" = "raised,raised,True,raised,False" ]; then
        pass TE-06 "... a dict or text with extends raises, and the config loaded before it stays in force"
    else fail TE-06 "a dict or text with extends" "$R"; fi
    if [ "$(got own),$(got none)" = "True,False" ]; then pass TE-07 "control: ... a dict with no extends loads, bans and allows"
    else fail TE-07 "a dict with no extends" "$R"; fi

    setup_isolated_trust; mkdir signed
    "$NAAB" --keygen signed/k.pem >/dev/null 2>&1; "$NAAB" --trust-key signed/k.pem.pub >/dev/null 2>&1
    printf '{%s,%s}' "$HEAD" "$BAN" > signed/govern.json
    NAAB_SIGNING_KEY=signed/k.pem "$NAAB" --sign-governance signed/govern.json >/dev/null 2>&1
    cat > sig.py <<'PY'
import os, sys
sys.path.insert(0, sys.argv[1])
from bindings.python.naab_governance import GovernanceEngine
e = GovernanceEngine(lib_path=os.path.join(os.getcwd(), "no-such-library"))
try:
    e.load_config("signed/govern.json")
    r = "loaded, blocked=%s" % e.scan("python", "frobnicate(1)\n")["blocked"]
except RuntimeError:
    r = "refused"
sys.stdout.write(r + "\n")
PY
    a="$(python3 sig.py "$REPO" 2>&1 | tr -d '\r')"
    printf '{%s}' "$HEAD" > signed/govern.json      # the ban taken out, the old signature left
    b="$(python3 sig.py "$REPO" 2>&1 | tr -d '\r')"
    teardown_isolated_trust; isolate_trust_store
    if [ "$a" = "loaded, blocked=True" ] && [ "$b" = refused ]; then
        pass TE-08 "... a file changed after it was signed is refused, and loads as signed"
    else fail TE-08 "the binding's fallback did not check the signature" "as signed: $a"$'\n'"changed: $b"; fi
fi

echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" = 0 ] && [ "$UNM" = 0 ]
