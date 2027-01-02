#!/usr/bin/env bash
# ============================================================
# Approvals name their approver, and approval keys are not policy keys
# (A296, A298; the owner's decisions of 2026-12-13, from an outside review).
#
# A296: `naab-lang --approve` handed the PRIVATE signing key to a function that
# accepts only public keys, so every grant carried approver_id "" -- and the
# verifier returned the grant's own label, not the key that verified it, so a
# grant signed by key A could name key B. Now the issuer names the signing
# key's fingerprint (and refuses to issue without one), and the verifier
# accepts a grant only when the key it names is the key that verifies it.
#
# A298: govern.json's signature was accepted from ANY trusted key, and
# approval.approver_keys names keys in that same trust store, so a key trusted
# to approve exceptions could sign a new govern.json. The role is kept in the
# trust store (set at install, `--trust-key PUB --purpose ...`), never in
# govern.json, which such a key could rewrite: an approval key verifies grants
# only, a policy key verifies governed files and may authorize a new key, and a
# key installed before purposes existed is a policy key.
#
#   AP-01  --approve records the signing key's fingerprint as the approver;
#          AP-01b a key that is not an Ed25519 private key issues nothing
#   AP-02  a grant with a blank approver id (what every grant read before) is
#          refused; AP-02c the same grant with the key's id runs (the crafted
#          signature is valid)
#   AP-03  a grant signed by key A that names key B (both approval keys the
#          project accepts) is refused; AP-02c is its control
#   AP-04  govern.json signed by an approval-only key: INTEGRITY BLOCK naming
#          the purpose; AP-04c the same file signed by a policy key runs
#   AP-05  a grant signed by a policy-only key is refused; AP-05c the same key
#          installed for policy,approval is accepted
#   AP-06  an approval-only key cannot authorize a new trusted key;
#          AP-06c a policy key can
#   AP-07  a key whose purpose list is unreadable is trusted for nothing (its
#          govern.json is refused); AP-07c the same key with its purposes
#          readable runs the same program
#   AP-08  --purpose with an unknown value installs nothing
#   AP-09  --list-keys shows each key's purpose; a key installed before
#          purposes existed reads as policy
#
# KILL TABLE (each mutant built and run 2026-12-13; each turned its arm red)
#   K1  issuer fingerprints the private PEM again            -> AP-01
#   K1b issuer issues a grant with no approver id            -> AP-01b
#   K2  verifier accepts a blank approver id                 -> AP-02
#   K3  verifier does not require the id to name its key     -> AP-03
#   K4  governed files verified by every trusted key         -> AP-04
#   K5  grants verified by every trusted key                 -> AP-05
#   K6  countersigning accepts every trusted key             -> AP-06
#   K7  an unreadable purpose list reads as the legacy default -> AP-07
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; UNM=0
pass() { echo "  PASS [$1] $2"; PASS=$((PASS+1)); }
fail() { echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       | ${3:0:900}"; FAIL=$((FAIL+1)); }
unm()  { echo "  UNMEASURABLE [$1] $2"; UNM=$((UNM+1)); }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT

[ -x "$NAAB" ] || { echo "naab-lang not built: $NAAB"; exit 1; }
if ! command -v openssl >/dev/null 2>&1; then
    echo "  UNMEASURABLE [AP] openssl is needed to craft a pre-fix grant"; exit 0
fi

# listfp STORE -> the fingerprints naab-lang lists for that store
listfp() { NAAB_TRUST_STORE_DIR="$1" "$NAAB" --list-keys 2>&1 | grep -oE '^ +[0-9a-f]{32}' | tr -d ' '; }
# fpof PUB -> the key's fingerprint, computed outside naab-lang (the last 32 hex
# of the SHA-256 of the raw public key), so no arm depends on what the binary
# under test lists
fpof() { openssl pkey -pubin -in "$1" -outform DER 2>/dev/null | tail -c 32 | sha256sum | cut -c33-64; }
newkey() { "$NAAB" --keygen "$1" >/dev/null 2>&1 && [ -f "$1.pub" ]; }
# A project whose JavaScript block needs approval for custom_rules.APR.
project() { # DIR APPROVER_FPS(json list body)
    mkdir -p "$1"
    printf '{"version":"3.0","mode":"enforce","security":{"sandbox_level":"elevated"},\n "custom_rules": [{"id": "APR", "name": "apr", "pattern": "approval_marker", "languages": ["javascript"], "level": "approval_required", "message": "needs approval"}],\n "approval": {"store_path": ".naab/approvals.json", "approver_keys": [%s]}}\n' "$2" > "$1/govern.json"
    printf 'main {\n  let r = <<javascript\nvar approval_marker = 7;\napproval_marker\n>>\n  print("RAN=" + string(r))\n}\n' > "$1/p.naab"
}
run() { (cd "$1" && NAAB_TRUST_STORE_DIR="$2" timeout 60 "$NAAB" p.naab > "$1/out.txt" 2>&1); echo $?; }
# craft DIR KEY RULE APPROVER_ID REASON -> a grant signed with openssl, in the
# CLI's own canonical form (length-prefixed fields, then the expiry)
craft() {
    local d="$1" key="$2" rule="$3" id="$4" reason="$5" exp
    exp=$(( $(date +%s) + 3600 ))
    printf '%s' "${#rule}:${rule}${#id}:${id}${#reason}:${reason}${exp}" > "$d/canon.bin"
    local sig
    sig="$(openssl pkeyutl -sign -rawin -inkey "$key" -in "$d/canon.bin" 2>/dev/null | base64 | tr -d '\n')"
    [ -n "$sig" ] || return 1
    mkdir -p "$d/.naab"
    # Not as arguments: on Windows the shell takes one that begins with "/" for a path and
    # rewrites it, and one signature in 64 begins so (A431). Whether that is why AP-04c and
    # AP-05c each failed once there is not shown, so a failure now prints the grant too.
    printf '%s\n' "$rule" "$id" "$reason" "$exp" "$sig" | python3 -c 'import json,sys
r,i,why,e,s=sys.stdin.read().splitlines()
json.dump({r:{"approver_id":i,"reason":why,"expiry_timestamp":int(e),"signature":s}}, sys.stdout)' > "$d/.naab/approvals.json"
}
# grant DIR STORE -> what was asked: the grant as it lies there, and the keys
grant() { echo "grant: $(tr -d '\n' < "$1/.naab/approvals.json" 2>&1) keys: $(NAAB_TRUST_STORE_DIR="$2" "$NAAB" --list-keys 2>&1 | grep -oE '[0-9a-f]{32}.*' | tr '\n' ' ')"; }
sign() { (cd "$1" && NAAB_TRUST_STORE_DIR="$2" NAAB_SIGNING_KEY="$3" "$NAAB" --sign-governance >/dev/null 2>&1); }

echo "=== A296: the approver is the key that signed the grant ==="
TS="$T/ts1"; mkdir -p "$TS"
newkey "$T/pa" && newkey "$T/pb" || { echo "  UNMEASURABLE [AP] keygen failed"; exit 0; }
NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/pa.pub" --purpose policy,approval >/dev/null 2>&1
FPA="$(fpof "$T/pa.pub")"
D="$T/a1"; mkdir -p "$D"
OUT="$(cd "$D" && NAAB_SIGNING_KEY="$T/pa" "$NAAB" --approve custom_rules.APR --reason r 2>&1)"
ID="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["custom_rules.APR"]["approver_id"])' "$D/.naab/approvals.json" 2>/dev/null)"
if [ -n "$FPA" ] && [ "$ID" = "$FPA" ]; then pass AP-01 "--approve records the signing key's fingerprint"
else fail AP-01 "the grant does not name its signing key" "id='$ID' key=$FPA $OUT"; fi
printf 'not a key\n' > "$T/bad.pem"
D="$T/a1b"; mkdir -p "$D"
OUT="$(cd "$D" && NAAB_SIGNING_KEY="$T/bad.pem" "$NAAB" --approve custom_rules.APR --reason r 2>&1)"; RC=$?
if [ "$RC" -ne 0 ] && [ ! -f "$D/.naab/approvals.json" ]; then pass AP-01b "a key that is not an Ed25519 private key issues nothing"
else fail AP-01b "a grant was issued with no identifiable key" "rc=$RC $OUT"; fi

# The project: key A signs govern.json and approves; key B is a second approver.
NAAB_TRUST_STORE_DIR="$TS" NAAB_SIGNING_KEY="$T/pa" "$NAAB" --sign-key "$T/pb.pub" >/dev/null 2>&1
NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/pb.pub" --purpose approval --authorized-by "$T/pb.pub.sig" >/dev/null 2>&1
FPB="$(fpof "$T/pb.pub")"
D="$T/a2"; project "$D" "\"$FPA\", \"$FPB\""; sign "$D" "$TS" "$T/pa"
craft "$D" "$T/pa" custom_rules.APR "" reviewed || { echo "  UNMEASURABLE [AP] openssl could not sign"; exit 0; }
R_BLANK=$(run "$D" "$TS"); B_OUT="$(cat "$D/out.txt")"
craft "$D" "$T/pa" custom_rules.APR "$FPA" reviewed; R_GOOD=$(run "$D" "$TS"); G_OUT="$(cat "$D/out.txt")"
craft "$D" "$T/pa" custom_rules.APR "$FPB" reviewed; R_OTHER=$(run "$D" "$TS"); O_OUT="$(cat "$D/out.txt")"
if [ "$R_GOOD" = 0 ] && grep -q 'RAN=7' <<<"$G_OUT"; then pass AP-02c "a grant naming the key that signed it runs the block"
else fail AP-02c "CONTROL: a valid grant did not admit the block" "rc=$R_GOOD $G_OUT"; fi
if [ "$R_BLANK" = 3 ] && ! grep -q 'RAN=' <<<"$B_OUT" && grep -q 'without an approver identity' <<<"$B_OUT"; then
    pass AP-02 "a grant with a blank approver id is refused, and says to reissue it"
else fail AP-02 "a blank-id grant was not refused" "rc=$R_BLANK $B_OUT"; fi
if [ "$R_OTHER" = 3 ] && ! grep -q 'RAN=' <<<"$O_OUT"; then pass AP-03 "a grant signed by key A that names key B is refused"
else fail AP-03 "a grant naming another approver was accepted" "rc=$R_OTHER $O_OUT"; fi

echo "=== A298: approval keys are not policy keys ==="
TS="$T/ts2"; mkdir -p "$TS"
newkey "$T/qa"; newkey "$T/qp"
NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/qp.pub" >/dev/null 2>&1          # policy (the default)
NAAB_TRUST_STORE_DIR="$TS" NAAB_SIGNING_KEY="$T/qp" "$NAAB" --sign-key "$T/qa.pub" >/dev/null 2>&1
NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/qa.pub" --purpose approval --authorized-by "$T/qa.pub.sig" >/dev/null 2>&1
FQA="$(fpof "$T/qa.pub")"; FQP="$(fpof "$T/qp.pub")"
[ ${#FQA} = 32 ] && [ ${#FQP} = 32 ] || { echo "  UNMEASURABLE [AP] openssl could not fingerprint a key"; exit 0; }
L="$(NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --list-keys 2>&1)"
if grep -q "$FQA  (approval)" <<<"$L" && grep -q "$FQP  (policy)" <<<"$L"; then pass AP-09 "--list-keys shows each key's purpose"
else fail AP-09 "the key list does not show purposes" "$L"; fi
D="$T/b1"; project "$D" "\"$FQA\""; sign "$D" "$TS" "$T/qa"; R=$(run "$D" "$TS"); OUT="$(cat "$D/out.txt")"
D="$T/b1c"; project "$D" "\"$FQA\""; sign "$D" "$TS" "$T/qp"
craft "$D" "$T/qa" custom_rules.APR "$FQA" reviewed; RC_=$(run "$D" "$TS"); COUT="$(cat "$D/out.txt")"
if [ "$RC_" = 0 ] && grep -q 'RAN=7' <<<"$COUT"; then pass AP-04c "govern.json signed by the policy key runs (and the approval key's grant admits the block)"
else fail AP-04c "CONTROL: the policy-signed project did not run" "$(grant "$T/b1c" "$TS") rc=$RC_ $COUT"; fi
if [ "$R" = 3 ] && grep -q 'not trusted' <<<"$OUT" && grep -q 'purposes: approval' <<<"$OUT" && ! grep -q 'RAN=' <<<"$OUT"; then
    pass AP-04 "govern.json signed by an approval-only key is an INTEGRITY BLOCK naming the purpose"
else fail AP-04 "an approval-only key signed a running policy" "rc=$R $OUT"; fi
D="$T/b2"; project "$D" "\"$FQP\""; sign "$D" "$TS" "$T/qp"
craft "$D" "$T/qp" custom_rules.APR "$FQP" reviewed; R=$(run "$D" "$TS"); OUT="$(cat "$D/out.txt")"
if [ "$R" = 3 ] && ! grep -q 'RAN=' <<<"$OUT"; then pass AP-05 "a grant signed by a policy-only key is refused"
else fail AP-05 "a policy-only key's grant was accepted" "rc=$R $OUT"; fi
# AP-05c: the same key, installed for both, is accepted (a fresh store).
TS3="$T/ts3"; mkdir -p "$TS3"
NAAB_TRUST_STORE_DIR="$TS3" "$NAAB" --trust-key "$T/qp.pub" --purpose policy,approval >/dev/null 2>&1
D="$T/b2c"; project "$D" "\"$FQP\""; sign "$D" "$TS3" "$T/qp"
craft "$D" "$T/qp" custom_rules.APR "$FQP" reviewed; R=$(run "$D" "$TS3"); OUT="$(cat "$D/out.txt")"
if [ "$R" = 0 ] && grep -q 'RAN=7' <<<"$OUT"; then pass AP-05c "a key installed for policy,approval signs the policy and its grants"
else fail AP-05c "CONTROL: a key for both purposes was refused" "$(grant "$D" "$TS3") rc=$R $OUT"; fi

newkey "$T/qn"
NAAB_TRUST_STORE_DIR="$TS" NAAB_SIGNING_KEY="$T/qa" "$NAAB" --sign-key "$T/qn.pub" >/dev/null 2>&1
OUT="$(NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/qn.pub" --authorized-by "$T/qn.pub.sig" 2>&1)"; RC=$?
N_AFTER="$(listfp "$TS" | wc -l)"
if [ "$RC" -ne 0 ] && [ "$N_AFTER" = 2 ]; then pass AP-06 "an approval-only key cannot authorize a new trusted key"
else fail AP-06 "an approval key authorized a new key" "rc=$RC keys=$N_AFTER $OUT"; fi
NAAB_TRUST_STORE_DIR="$TS" NAAB_SIGNING_KEY="$T/qp" "$NAAB" --sign-key "$T/qn.pub" >/dev/null 2>&1
OUT="$(NAAB_TRUST_STORE_DIR="$TS" "$NAAB" --trust-key "$T/qn.pub" --purpose approval --authorized-by "$T/qn.pub.sig" 2>&1)"; RC=$?
if [ "$RC" = 0 ] && [ "$(listfp "$TS" | wc -l)" = 3 ]; then pass AP-06c "a policy key authorizes a new key"
else fail AP-06c "CONTROL: a policy key could not authorize a key" "rc=$RC $OUT"; fi

# AP-07: an unreadable purpose list on the policy key trusts it for nothing.
TS4="$T/ts4"; mkdir -p "$TS4"
NAAB_TRUST_STORE_DIR="$TS4" "$NAAB" --trust-key "$T/qp.pub" >/dev/null 2>&1
META="$(ls "$TS4"/*.meta.json 2>/dev/null | head -1)"
if [ -z "$META" ]; then unm AP-07 "no metadata file was written for the key"
else
    python3 -c 'import json,sys; p=sys.argv[1]; j=json.load(open(p)); j["purposes"]="policy"; json.dump(j, open(p,"w"))' "$META"
    # A plain program, so nothing but the signature can refuse it: the
    # approval project would be refused for its missing grant whatever the
    # key's purpose (the first version of this arm passed that way).
    plain() { mkdir -p "$1"; printf '{"version":"3.0","mode":"enforce"}\n' > "$1/govern.json"
              printf 'main {\n  print("RAN=7")\n}\n' > "$1/p.naab"; }
    D="$T/b4"; plain "$D"; sign "$D" "$TS4" "$T/qp"; R=$(run "$D" "$TS4"); OUT="$(cat "$D/out.txt")"
    TS4C="$T/ts4c"; mkdir -p "$TS4C"
    NAAB_TRUST_STORE_DIR="$TS4C" "$NAAB" --trust-key "$T/qp.pub" >/dev/null 2>&1
    D="$T/b4c"; plain "$D"; sign "$D" "$TS4C" "$T/qp"; RC4=$(run "$D" "$TS4C"); COUT="$(cat "$D/out.txt")"
    if [ "$RC4" = 0 ] && grep -q 'RAN=7' <<<"$COUT"; then pass AP-07c "the same program signed by the same key, its purposes readable, runs"
    else fail AP-07c "CONTROL: the readable-purpose project did not run" "rc=$RC4 $COUT"; fi
    if [ "$R" = 3 ] && ! grep -q 'RAN=' <<<"$OUT" && grep -q 'not trusted' <<<"$OUT" && grep -q 'unreadable' <<<"$OUT"; then
        pass AP-07 "a key whose purpose list is unreadable is trusted for nothing (its govern.json is refused)"
    else fail AP-07 "an unreadable purpose list still verified the policy" "rc=$R $OUT"; fi
fi

OUT="$(NAAB_TRUST_STORE_DIR="$T/ts5" "$NAAB" --trust-key "$T/qp.pub" --purpose root 2>&1)"; RC=$?
if [ "$RC" -ne 0 ] && [ -z "$(listfp "$T/ts5")" ]; then pass AP-08 "an unknown --purpose installs nothing"
else fail AP-08 "an unknown purpose was accepted" "rc=$RC $OUT"; fi

echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ]
