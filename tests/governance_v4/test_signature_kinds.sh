#!/usr/bin/env bash
# test_signature_kinds.sh -- a signature holds for the kind of file it was made
# for (A380), and a machine that has a key refuses one it cannot check (A382).
#
# A380. NAAb signs a project's rules, its drift baseline and its capability
# manifests with one key, and with the same key (when audit.provenance names it)
# the evidence records a run writes. Nothing in a signature said which. So the
# project's own signed baseline, copied over govern.json, loaded as signed rules
# with no rule in them; and so did a signed refusal record lifted out of the
# project's telemetry file. Either needs write access to the project and no key.
# Now a baseline's and a manifest's signature also covers a line that says what
# the file is; rules are signed as before, so nothing signed has to be signed
# again; and a file that is plainly another signed kind is no rules file, whoever
# signed it.
#
# A382. With only a legacy key (NAAB_GOVERN_KEY) on the machine, a changed
# govern.json passed with any text in the form of an Ed25519 signature: the kind
# of check was chosen by the file being judged, and "no trusted key" was read as
# "nobody set up keys here".
#
#   SK-00  every place NAAb signs something is known here. A new one: say in
#          refuseSignedAsAnotherKind() how to tell it from rules, then count it.
#   SK-01  CONTROL: the real rules refuse the read; SK-01b loosened by hand they
#          are an INTEGRITY BLOCK.
#   SK-02  the project's signed baseline in place of its rules: refused.
#   SK-03  the same for one signed before the kind was named (`--sign-governance`
#          signs any file that way); SK-03b as a parent the rules extend.
#   SK-04  CONTROL: both baselines still do their own job; SK-04b a changed one
#          is refused.
#   SK-05  the kind alone decides: one JSON text that would be fine as rules,
#          signed as a baseline, is an INTEGRITY BLOCK as rules; SK-05c CONTROL:
#          signed as rules it loads.
#   SK-06  a manifest signed before the kind was named still approves its
#          program; SK-06b one signed as a baseline does not.
#   SK-07  signed rules in place of the baseline: refused as no baseline.
#   SK-08  a signed refusal record in place of the rules: refused.
#   SK-09  the shapes of the other signed files: refused as rules by name;
#          SK-09c CONTROL: rules with an unknown "files" or "run_id" key load.
#   SK-10  legacy key only: a changed govern.json with a made-up Ed25519
#          signature is refused; SK-10b CONTROL: its real legacy signature runs;
#          SK-10c a real Ed25519 signature is refused too, and says why;
#          SK-10d CONTROL: once that key is trusted, it runs.
#   SK-11  CONTROL: with no key at all an Ed25519-signed file still runs, with a
#          warning.
#   SK-12  legacy signatures name the kind too: a baseline's does not hold for
#          rules, and does for the baseline.
#
# RED on master 3581b7b3: SK-02, SK-03, SK-03b, SK-05, SK-06b, SK-07, SK-08, SK-09,
# SK-10, SK-10c, SK-12.
#
# Kill table (mutants, by hand, each a build of its own):
#   no file is refused by its shape                  SK-03, SK-03b, SK-08, SK-09
#   every kind is signed as rules are                SK-05, SK-06b, SK-12
#   a baseline need not hold "files"                 SK-07, SK-12
#   a legacy-key machine warns and goes on           SK-10, SK-10c
#   a manifest is judged as a baseline               SK-06b
#   a run's record is not one of the shapes          SK-08, SK-09
#   any "files" key makes a baseline                 SK-09c
#   a legacy signature covers the text alone         SK-12
set -uo pipefail
PASS=0; FAIL=0
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_sigkinds.XXXXXX")"
source "$REPO/tests/helpers/trust_setup.sh"
setup_isolated_trust
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY
ok()  { echo "  PASS $1: $2"; PASS=$((PASS+1)); }
bad() { echo "  FAIL $1: $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | head -8 | sed 's/^/      /'; FAIL=$((FAIL+1)); }
[ -x "$NAAB" ] || { echo "UNMEASURABLE: $NAAB not built"; exit 1; }

echo "=== what a signature is for (A380, A382) ==="
got=$(cd "$REPO" && grep -rnE "ed25519Sign\(|signText\(" src include --include=*.cpp --include=*.h \
      | grep -vE "^(src/runtime/crypto_utils\.cpp|include/naab/(crypto_utils|signed_text)\.h):" \
      | cut -d: -f1 | sort | uniq -c | awk '{print $2"="$1}' | tr '\n' ' ')
want="src/api/mcp_server.cpp=1 src/cli/main.cpp=2 src/runtime/app_image.cpp=1 src/runtime/governance_engine.cpp=1 src/runtime/governance_reports.cpp=3 "
if [ "$got" = "$want" ]; then ok SK-00 "every place that signs is known"
else bad SK-00 "a place that signs is new or gone" "want $want
got  $got"; fi

"$NAAB" --keygen "$W/key.pem" >/dev/null 2>&1
"$NAAB" --trust-key "$W/key.pem.pub" >/dev/null 2>&1
mkdir -p "$W/p"; cd "$W/p" || exit 1
echo "THE-SECRET" > secret.txt
cat > read.naab <<'EOF'
use file
main { print(file.read("secret.txt")) }
EOF
cat > fine.naab <<'EOF'
main { print("FINE") }
EOF
cat > govern.json <<'EOF'
{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
 "capabilities": {"filesystem": {"mode": "read", "blocked_paths": ["secret.txt"]}},
 "code_quality": {"drift_detection": {"enabled": true, "level": "hard", "baseline_path": "base.json"}},
 "telemetry": {"enabled": true, "output_file": "run.jsonl"},
 "audit": {"level": "full", "provenance": {"enabled": true, "sign_records": true, "record_attestations": true, "signing_key": "../key.pem"}}}
EOF
python3 -c 'import json,sys; json.load(sys.stdin.buffer)' < govern.json || { echo "UNMEASURABLE: bad fixture"; exit 1; }
sign() { NAAB_SIGNING_KEY="$W/key.pem" "$NAAB" "$@" >/dev/null 2>&1; }
# run DIR PROGRAM -> OUT RC
run() { OUT=$(cd "$1" && timeout 60 "$NAAB" run "$2" 2>&1); RC=$?; }
read_it() { grep -q "THE-SECRET" <<<"$OUT"; }

# Two baselines of one program: as NAAb signs them now, and as before.
sign --sign-governance
NAAB_SIGNING_KEY="$W/key.pem" "$NAAB" run --drift-baseline-save fine.naab >/dev/null 2>&1
if [ ! -s base.json ] || [ ! -s base.json.sig ]; then echo "UNMEASURABLE: no signed baseline was saved"; exit 1; fi
cp base.json old.json; sign --sign-governance old.json
[ -s old.json.sig ] || { echo "UNMEASURABLE: no old-form signature"; exit 1; }

run . read.naab
if [ "$RC" -eq 3 ] && ! read_it && grep -q "blocked" <<<"$OUT"; then ok SK-01 "CONTROL: the real rules refuse the read"
else bad SK-01 "the rules did not refuse (rc=$RC) -- every arm is UNMEASURABLE" "$OUT"; exit 1; fi
cp run.jsonl "$W/evidence.jsonl"

# copy NAME: a project directory with the same programs and no rules yet
copy() { rm -rf "${W:?}/$1"; mkdir "$W/$1"; cp read.naab fine.naab secret.txt base.json base.json.sig "$W/$1/"; }
copy loose; sed 's/"blocked_paths": \["secret.txt"\]/"blocked_paths": []/' govern.json > "$W/loose/govern.json"
cp govern.json.sig "$W/loose/"
run "$W/loose" read.naab
if [ "$RC" -eq 3 ] && ! read_it && grep -q "INTEGRITY BLOCK" <<<"$OUT"; then ok SK-01b "CONTROL: loosened by hand it is an INTEGRITY BLOCK"
else bad SK-01b "the changed rules ran (rc=$RC)" "$OUT"; fi

copy asnew; cp base.json "$W/asnew/govern.json"; cp base.json.sig "$W/asnew/govern.json.sig"
run "$W/asnew" read.naab
if [ "$RC" -ne 0 ] && ! read_it; then ok SK-02 "a signed baseline in place of the rules is refused (exit $RC)"
else bad SK-02 "a signed baseline loaded as rules (rc=$RC)" "$OUT"; fi
copy asold; cp old.json "$W/asold/govern.json"; cp old.json.sig "$W/asold/govern.json.sig"
run "$W/asold" read.naab
if [ "$RC" -eq 4 ] && ! read_it && grep -q "it is a drift baseline" <<<"$OUT"; then ok SK-03 "one signed before the kind was named: refused, and named (exit 4)"
else bad SK-03 "an old signed baseline loaded as rules (rc=$RC)" "$OUT"; fi
copy parent; cp old.json "$W/parent/parent.json"; cp old.json.sig "$W/parent/parent.json.sig"
printf '{"version": "3.0", "mode": "enforce", "extends": "./parent.json", "security": {"sandbox_level": "elevated"}}\n' > "$W/parent/govern.json"
sign --sign-governance "$W/parent/govern.json"
run "$W/parent" read.naab
if [ "$RC" -ne 0 ] && ! read_it; then ok SK-03b "in place of a parent the rules extend: refused (exit $RC)"
else bad SK-03b "a baseline stood in for a parent (rc=$RC)" "$OUT"; fi

run . fine.naab; r1=$RC; o1=$OUT
copy own; cp govern.json govern.json.sig "$W/own/"; cp old.json "$W/own/base.json"; cp old.json.sig "$W/own/base.json.sig"
# A baseline is bound to its project's folder; this one is checked in place.
mv base.json.sig new.sig; cp old.json.sig base.json.sig; run . fine.naab; r2=$RC; o2=$OUT; mv new.sig base.json.sig
if [ "$r1" -eq 0 ] && [ "$r2" -eq 0 ] && grep -q "^FINE" <<<"$o1" && grep -q "^FINE" <<<"$o2"; then ok SK-04 "CONTROL: a baseline does its own job, signed now or before"
else bad SK-04 "a baseline was refused as a baseline (new rc=$r1, old rc=$r2)" "$o1
$o2"; fi
cp base.json keep.json; sed 's/"version": 2/"version": 3/' keep.json > base.json; run . fine.naab; cp keep.json base.json
if [ "$RC" -eq 3 ] && ! grep -q "^FINE" <<<"$OUT"; then ok SK-04b "CONTROL: a changed baseline is refused"
else bad SK-04b "a changed baseline passed (rc=$RC)" "$OUT"; fi

# One text, two signatures. The rules name it as their baseline, so
# --sign-baseline signs it as one.
copy kind; printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}}\n' > "$W/kind/rules.json"
printf '{"version": "3.0", "mode": "enforce", "code_quality": {"drift_detection": {"enabled": true, "baseline_path": "rules.json"}}}\n' > "$W/kind/govern.json"
( cd "$W/kind" && sign --sign-governance && sign --sign-baseline )
if [ -s "$W/kind/rules.json.sig" ]; then
    cp "$W/kind/rules.json" "$W/kind/govern.json"; cp "$W/kind/rules.json.sig" "$W/kind/govern.json.sig"; run "$W/kind" fine.naab
    if [ "$RC" -eq 3 ] && grep -q "INTEGRITY BLOCK" <<<"$OUT"; then ok SK-05 "signed as a baseline, it is no signature of rules"
    else bad SK-05 "a baseline's signature held for rules (rc=$RC)" "$OUT"; fi
    ( cd "$W/kind" && sign --sign-governance ); run "$W/kind" fine.naab
    if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT"; then ok SK-05c "CONTROL: signed as rules, the same text loads"
    else bad SK-05c "the control was refused (rc=$RC)" "$OUT"; fi
else bad SK-05 "UNMEASURABLE: --sign-baseline wrote nothing"; fi

copy man; ( cd "$W/man" && printf '{"version": "3.0", "mode": "enforce", "manifest": {"required": true}, "security": {"sandbox_level": "elevated"}, "code_quality": {"drift_detection": {"enabled": false, "baseline_path": "fine.manifest.json"}}}\n' > govern.json && sign --sign-governance )
python3 - "$(sha256sum "$W/man/fine.naab" | cut -d' ' -f1)" > "$W/man/fine.manifest.json" <<'EOF'
import json, sys
print(json.dumps({"naab_manifest": 1, "program": {"file": "fine.naab", "sha256": sys.argv[1]}, "modules": {},
                  "actions": [], "languages": [], "hosts": [], "files": {"read": [], "write": []}, "agents": []}))
EOF
sign --sign-governance "$W/man/fine.manifest.json"; run "$W/man" fine.naab
if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT" && grep -q "manifest applied" <<<"$OUT"; then ok SK-06 "a manifest signed before the kind was named still approves its program"
else bad SK-06 "an old signed manifest was refused (rc=$RC)" "$OUT"; fi
( cd "$W/man" && sign --sign-baseline ); run "$W/man" fine.naab
if [ "$RC" -eq 3 ] && ! grep -q "^FINE" <<<"$OUT"; then ok SK-06b "a manifest signed as a baseline approves nothing"
else bad SK-06b "a baseline's signature approved a program (rc=$RC)" "$OUT"; fi

mv base.json b.keep; mv base.json.sig s.keep; cp govern.json base.json; cp govern.json.sig base.json.sig
run . fine.naab; mv b.keep base.json; mv s.keep base.json.sig
if [ "$RC" -eq 3 ] && ! grep -q "^FINE" <<<"$OUT" && grep -q "is not a drift baseline" <<<"$OUT"; then ok SK-07 "signed rules in place of the baseline: refused as no baseline"
else bad SK-07 "signed rules passed for a baseline (rc=$RC)" "$OUT"; fi

copy rec
python3 -c '
import json, sys
# The record exactly as it was signed: what is added after signing taken off.
for raw in sys.stdin.buffer:
    d = json.loads(raw)
    if d.get("event_type") == "RefusalAttestation" and "signature" in d:
        sig = d.pop("signature")
        for k in ("key_fingerprint", "prev_hash", "hash"): d.pop(k, None)
        text = json.dumps(d, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
        sys.stdout.buffer.write((text + "\n" + "ed25519:" + sig).encode("utf-8")); break
' < "$W/evidence.jsonl" > "$W/rec/both"
if [ -s "$W/rec/both" ]; then
    head -1 "$W/rec/both" | tr -d '\r\n' > "$W/rec/govern.json"; tail -1 "$W/rec/both" | tr -d '\r\n' > "$W/rec/govern.json.sig"
    run "$W/rec" read.naab
    if [ "$RC" -eq 4 ] && ! read_it && grep -q "it is a record of a run" <<<"$OUT"; then ok SK-08 "a signed refusal record in place of the rules: refused, and named"
    else bad SK-08 "a signed evidence record loaded as rules (rc=$RC)" "$OUT"; fi
else bad SK-08 "UNMEASURABLE: the run wrote no signed refusal record" "$(head -c 400 "$W/evidence.jsonl")"; fi

# By shape alone, on a machine with no key (so nothing else can refuse).
export NAAB_TRUST_STORE_DIR_KEEP="$NAAB_TRUST_STORE_DIR"
export NAAB_TRUST_STORE_DIR="$W/no-such-store"
copy shape; n=0; wrong=""
while IFS='|' read -r what json; do
    printf '%s\n' "$json" > "$W/shape/govern.json"; run "$W/shape" fine.naab; n=$((n+1))
    { [ "$RC" -eq 4 ] && grep -q "it is $what" <<<"$OUT"; } || wrong="$wrong
$what: rc=$RC"
done <<'EOF'
a drift baseline|{"files": {"p.naab": {}}, "version": 2}
a capability manifest|{"naab_manifest": 1, "program": {"file": "p.naab", "sha256": ""}, "actions": []}
a record of a run|{"action": "run", "agent_config": "", "turn": 0, "pressure": 0.0, "run_id": "x"}
a record of a run|{"event_type": "OutputAdmissibilityAttestation", "run_id": "x", "admissible": false}
a record of a run|{"naab_mcp_attestation": 1, "call_id": "x", "tool": "naab_run", "signed": true}
EOF
if [ "$n" -eq 5 ] && [ -z "$wrong" ]; then ok SK-09 "the five shapes of the other signed files are refused by name"
else bad SK-09 "a file of another kind loaded as rules ($n tried)" "$wrong"; fi
printf '{"version": "3.0", "mode": "enforce", "files": {"a": 1}, "run_id": "mine"}\n' > "$W/shape/govern.json"; run "$W/shape" fine.naab
if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT"; then ok SK-09c "CONTROL: rules with an unknown \"files\" and \"run_id\" key load"
else bad SK-09c "real rules were refused (rc=$RC)" "$OUT"; fi

# --- a machine with only a legacy key ----------------------------------------
copy hmac; printf '{"version": "3.0", "mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "read", "blocked_paths": ["secret.txt"]}}}\n' > "$W/hmac/govern.json"
export NAAB_GOVERN_KEY="a-legacy-key"
( cd "$W/hmac" && "$NAAB" --sign-governance >/dev/null 2>&1 ); cp "$W/hmac/govern.json" "$W/hmac/real.json"; cp "$W/hmac/govern.json.sig" "$W/hmac/real.sig"
run "$W/hmac" fine.naab
if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT" && grep -q "^hmac:" "$W/hmac/real.sig"; then ok SK-10b "CONTROL: the real legacy signature runs"
else bad SK-10b "the legacy signature was refused (rc=$RC)" "$OUT"; fi
sed 's/"blocked_paths": \["secret.txt"\]/"blocked_paths": []/' "$W/hmac/real.json" > "$W/hmac/govern.json"
printf 'ed25519:AAAA:1' > "$W/hmac/govern.json.sig"; run "$W/hmac" read.naab
if [ "$RC" -eq 3 ] && ! read_it && grep -q "INTEGRITY BLOCK" <<<"$OUT"; then ok SK-10 "changed rules with a made-up Ed25519 signature: refused"
else bad SK-10 "changed rules ran on a made-up signature (rc=$RC)" "$OUT"; fi
cp "$W/hmac/real.json" "$W/hmac/govern.json"; ( cd "$W/hmac" && sign --sign-governance ); run "$W/hmac" fine.naab
if [ "$RC" -eq 3 ] && grep -q "only a legacy key" <<<"$OUT" && grep -q "^ed25519:" "$W/hmac/govern.json.sig"; then ok SK-10c "a real Ed25519 signature it cannot check is refused, and says why"
else bad SK-10c "an unchecked signature was accepted (rc=$RC)" "$OUT"; fi
export NAAB_TRUST_STORE_DIR="$NAAB_TRUST_STORE_DIR_KEEP"; run "$W/hmac" fine.naab
if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT"; then ok SK-10d "CONTROL: once the signer's key is trusted, it runs"
else bad SK-10d "a checked signature was refused (rc=$RC)" "$OUT"; fi
export NAAB_TRUST_STORE_DIR="$W/no-such-store"; unset NAAB_GOVERN_KEY; run "$W/hmac" fine.naab
if [ "$RC" -eq 0 ] && grep -q "^FINE" <<<"$OUT" && grep -q "no trusted keys" <<<"$OUT"; then ok SK-11 "CONTROL: with no key at all it runs, with a warning"
else bad SK-11 "no key at all: rc=$RC" "$OUT"; fi

export NAAB_GOVERN_KEY="a-legacy-key"
copy hkind; cp "$W/kind/rules.json" "$W/hkind/"
printf '{"version": "3.0", "mode": "enforce", "code_quality": {"drift_detection": {"enabled": true, "level": "hard", "baseline_path": "rules.json"}}}\n' > "$W/hkind/govern.json"
( cd "$W/hkind" && "$NAAB" --sign-governance && "$NAAB" --sign-baseline ) >/dev/null 2>&1
run "$W/hkind" fine.naab; o1=$OUT   # its signature holds: what is refused is the shape
cp "$W/hkind/rules.json" "$W/hkind/govern.json"; cp "$W/hkind/rules.json.sig" "$W/hkind/govern.json.sig"; run "$W/hkind" fine.naab
if [ "$RC" -eq 3 ] && grep -q "INTEGRITY BLOCK" <<<"$OUT" && grep -q "is not a drift baseline" <<<"$o1"; then ok SK-12 "a legacy signature of a baseline holds for the baseline, not for rules"
else bad SK-12 "a legacy baseline signature held for rules (rc=$RC)" "$o1
$OUT"; fi

echo ""
echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
