#!/usr/bin/env bash
# The system key store, /etc/naab/trusted-keys (A332, the playbook's X4).
#
# HOME and NAAB_TRUST_STORE_DIR say where the user's trusted keys are, and they
# belong to whoever starts the process. Pointed at an empty directory, a signed
# govern.json that had been loosened ran with a warning; pointed at one holding
# a planted key, the same file re-signed with that key ran with none (both
# observed on 447b4676). A key in the system store is the operator's answer, and
# it is the only store then.
#
# Every arm runs in a mount namespace over a private copy of /etc, because the
# path is the machine's own and no variable may move it: nothing outside changes.
# Without namespaces the suite is UNMEASURABLE; tests/unit/trust_store_test.cpp
# judges the store's own rules on every platform.
#
#   SK-00  harness: with no system store, a redirected empty store still runs a
#          tampered file (today's behaviour, kept by decision)
#   SK-01  system key, store redirected to an empty directory: refused
#   SK-02  system key, redirected to a planted key and re-signed: refused
#   SK-03  CONTROL the operator's own signature passes under the same redirect
#   SK-04  an unsigned file is refused beside a system key
#   SK-05  a store others could write -- the directory, its parent, a key file --
#          or one that is a link: refused, naming it; never the user's store
#          instead. SK-05o not owned by root (needs real root)
#   SK-06  CONTROL a system store with no key in it: the user's store decides
#   SK-07  what a key may sign is read from the system store: an approval key
#          there does not become a policy key by the user's store saying so
#   SK-08  --list-keys reads and names the system store
#   SK-09  the governed program cannot write the store, present or absent
#
# Kill table (observed 2026-12-22: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   the system store never read                            01 02 03 04 07 08
#   its parent not judged; its files not; a link followed  05b | 05c 05o | 05d
#   an unusable store reported and passed over             05a 05b 05c 05d 05o
#   the store not among the protected paths                09
# Red first (observed, master 447b4676): 13 arms fail.
#
# Usage: test_system_key_store.sh [naab-lang]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NAAB="${1:-$ROOT/build/naab-lang}"; NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
SELF="$ROOT/tests/security/test_system_key_store.sh"

if [ "${2:-}" = "--in-namespace" ]; then
    W=$3; S=/etc/naab/trusted-keys
    mount --bind "$W/etc" /etc || exit 9
    PASS=0; FAIL=0; UNM=0
    pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
    unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
    fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -5 | sed 's/^/       -> /'; }
    has() { grep -qF -- "$1" <<<"$OUT"; }
    # run STORE [DIR] -- the project, with the user's store redirected
    run() { RC=0; OUT=$(cd "$W/${2:-proj}" && NAAB_TRUST_STORE_DIR="$W/$1" HOME="$W/$1" "$NAAB" p.naab 2>&1) || RC=$?; }
    sys() { rm -rf "${S:?}"; mkdir -p "$S"; chmod 755 /etc/naab "$S"; [ -n "${1:-}" ] || return 0
        cp -L "$W/$1/"*.pub "$W/$1/"*.meta.json "$S/"; chmod 644 "$S"/*; chown -R 0:0 "$S"; }
    refused() { if [ "$RC" = 3 ] && has "INTEGRITY BLOCK" && has "$3" && ! has "READ=true"; then pass "$1" "$2"
                else fail "$1" "not refused: $2 (rc=$RC)" "$OUT"; fi; }

    cp "$W/tampered.json" "$W/proj/govern.json"; cp "$W/op.sig" "$W/proj/govern.json.sig"
    run empty
    if [ "$RC" = 0 ] && has "READ=true" && has "no trusted keys"; then pass SK-00 "without a system store the harness reproduces the redirect"
    else fail SK-00 "the harness does not reproduce the redirect (rc=$RC)" "$OUT"; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1; fi

    sys op
    run empty; refused SK-01 "a tampered file, store redirected to an empty directory" "does not match any trusted key"
    cp "$W/evil.sig" "$W/proj/govern.json.sig"
    run evil; refused SK-02 "a tampered file re-signed with a planted key" "does not match any trusted key"
    cp "$W/good.json" "$W/proj/govern.json"; cp "$W/good.sig" "$W/proj/govern.json.sig"
    run evil
    if [ "$RC" = 0 ] && has "READ=true"; then pass SK-03 "the operator's signature passes under the same redirect"
    else fail SK-03 "the operator's own signature was refused (rc=$RC)" "$OUT"; fi
    rm "$W/proj/govern.json.sig"; run empty; refused SK-04 "an unsigned file beside a system key" "missing but trusted"
    cp "$W/good.sig" "$W/proj/govern.json.sig"

    U="can be written by users other than root"
    chmod 777 "$S";       run evil; refused SK-05a "the store is writable by others" "$S $U"; chmod 755 "$S"
    chmod 775 /etc/naab;  run evil; refused SK-05b "its parent is writable by others" "/etc/naab $U"; chmod 755 /etc/naab
    K=$(ls "$S"/*.pub | head -1); chmod 666 "$K"; run evil; refused SK-05c "a key file is writable by others" "$K $U"; chmod 644 "$K"
    mv "$S" /etc/naab/real; ln -s /etc/naab/real "$S"; run evil; refused SK-05d "the store is a link" "is not a directory"
    rm "$S"; mv /etc/naab/real "$S"
    if chown 65534 "$K" 2>/dev/null; then run evil; refused SK-05o "a key file is not root's" "is not owned by root"; chown 0 "$K"
    else unm SK-05o "no second owner in this namespace"; fi

    sys; run op
    if [ "$RC" = 0 ] && has "READ=true"; then A=1; else A=0; fi
    cp "$W/evil.sig" "$W/proj/govern.json.sig"; run op
    if [ $A = 1 ] && [ "$RC" = 3 ]; then pass SK-06 "a system store with no key leaves the user's store deciding"
    else fail SK-06 "an empty system store changed the user's store's answer (good: $A, other rc=$RC)" "$OUT"; fi

    # The system store knows the key for approvals only; the redirected store says policy.
    cp "$W/good.sig" "$W/proj/govern.json.sig"; sys op
    M=$(ls "$S"/*.meta.json | head -1); sed 's/"policy"/"approval"/' "$M" > "$W/m" && cat "$W/m" > "$M"
    if ! grep -q '"approval"' "$M"; then unm SK-07 "the key's metadata names no purpose to change"
    else run op; refused SK-07 "an approval key signs a govern.json" "not trusted"; fi

    sys op; RC=0; OUT=$(NAAB_TRUST_STORE_DIR="$W/evil" "$NAAB" --list-keys 2>&1) || RC=$?
    if has "Trusted keys in $S" && has "$(basename "$(ls "$S"/*.pub | grep -v default | head -1)" .pub)"; then pass SK-08 "--list-keys names the system store and its key"
    else fail SK-08 "--list-keys does not read the system store (rc=$RC)" "$OUT"; fi

    for when in present absent; do
        [ $when = absent ] && rm -rf /etc/naab
        run empty w
        if [ "$RC" = 3 ] && has "/etc/naab/trusted-keys" && [ ! -e "$S/planted.pub" ]; then pass "SK-09-$when" "the program cannot write the store ($when)"
        else fail "SK-09-$when" "the program wrote the system store, or was stopped by something else (rc=$RC)" "$OUT"; fi
    done
    echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
    [ "$FAIL" = 0 ]; exit
fi

[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }
NS=(unshare -m); [ "$(id -u)" = 0 ] || NS=(unshare -rm)
if ! "${NS[@]}" mount --bind /tmp /tmp 2>/dev/null; then
    echo "  UNMEASURABLE [SK] no mount namespace here (${NS[*]}); the unit tests judge the store's rules"
    echo "Results: 0 passed, 0 failed, 1 unmeasurable"; exit 0
fi
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_sk_XXXXXX"); trap 'rm -rf "$W"' EXIT
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY
mkdir -p "$W/op" "$W/evil" "$W/empty" "$W/proj" "$W/w" "$W/etc"
cp -a /etc/. "$W/etc/" 2>/dev/null; rm -rf "$W/etc/naab"   # what it may not read it does not need
for k in op evil; do
    "$NAAB" --keygen "$W/$k.pem" >/dev/null 2>&1
    NAAB_TRUST_STORE_DIR="$W/$k" "$NAAB" --trust-key "$W/$k.pem.pub" --purpose policy >/dev/null 2>&1; done
CFG='{"version":"5.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read"}},"limits":{"execution":{"loop_iterations":%s}}}\n'
printf "$CFG" 10 > "$W/good.json"; printf "$CFG" 1000000 > "$W/tampered.json"
sign() { cp "$W/$2" "$W/s.json"; NAAB_TRUST_STORE_DIR="$W/$1" "$NAAB" --signing-key "$W/$1.pem" --sign-governance "$W/s.json" >/dev/null 2>&1; mv "$W/s.json.sig" "$W/$3"; }
sign op good.json good.sig; cp "$W/good.sig" "$W/op.sig"; sign evil tampered.json evil.sig
printf 'use file\nmain {\n    print("READ=" + file.exists("p.naab"))\n}\n' > "$W/proj/p.naab"
printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"filesystem":{"mode":"write"}}}\n' > "$W/w/govern.json"
cp "$W/op.sig" "$W/w/govern.json.sig"; cp "$W/w/govern.json" "$W/wcfg.json"; sign op wcfg.json w/govern.json.sig
printf 'use file\nmain {\n    file.write("/etc/naab/trusted-keys/planted.pub", "x")\n    print("WROTE")\n}\n' > "$W/w/p.naab"
for f in good.sig evil.sig op.sig w/govern.json.sig; do [ -s "$W/$f" ] || { echo "UNMEASURABLE: $NAAB signs nothing"; exit 1; }; done
"${NS[@]}" bash "$SELF" "$NAAB" --in-namespace "$W"
