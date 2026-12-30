#!/usr/bin/env bash
# ============================================================
# test_sign_app.sh -- a signed app (naab-lang build with NAAB_SIGNING_KEY)
#
# One signature covers an app's contents page, and with it the whole file: which
# program starts, the rules in their order, where each import leads, and the
# SHA-256 of every file and of the NAAb inside. A machine that trusts a key runs
# only apps signed with it. tests/helpers/app_forge.py makes the changed apps, and
# always repairs their checksums, as whoever changes one on purpose would.
#
#   SA-00  CONTROL: an app taken apart and put together again still runs, so what
#          SA-02 refuses is the change and not the tool
#   SA-01  the key table: a machine with no key, with the author's, with another;
#          each with a signed and an unsigned app
#   SA-02  where the author's key is trusted, every change is refused and the
#          program prints nothing: a file, the program that starts, two rules files
#          swapped, an import led elsewhere, the NAAb inside, another app's
#          signature, no signature, another key, one made as govern.json's is
#          (c: the same changes to an unsigned app take effect)
#   SA-03  the same apps where no key is: a signature that does not hold refuses
#          there too; without one, or with another key's, the app runs (that is
#          what a signature cannot stop where nobody trusts a key)
#   SA-04  an app's page and signature are no signed govern.json (c: the same page
#          signed as rules is one, and sets none of the project's rules)
#   SA-05  a NAAB_SIGNING_KEY that cannot sign makes no app; --unsigned does
#   SA-06  a signed project: needs a key; rules changed after they were signed, or
#          signed by someone else, are not signed again (b: on a machine that
#          trusts a key, build says when the app will not run there)
#   SA-07  a key trusted for approvals only does not run an app
#   SA-08  inspect says what this machine makes of the key; the app itself names
#          the key and claims nothing about it
#   SA-09  the rules' own limit on a signature's age holds
#   SA-10  neither the private key nor its path is in the app
#   SA-11  one changed byte in the NAAb part and it does not start (c: the byte is
#          harmless, for with the page made to agree it runs)
#   SA-12  a machine with only a legacy key refuses both: it can check neither
#   SA-14  an app that is not signed, refused: it names the folder of the trusted keys
#          and what the person can do, and nothing of a project or its owner, on a
#          machine with only a legacy key too (A410; c: a project's folder run still
#          speaks of the owner)
#   SA-13  the app checks itself, so one built around another program is told by
#          the machine's own inspect: all ten changed apps, and a script that
#          prints what the app would
#
# Kill table (20 broken builds of naab-lang, each run through this suite,
# 2026-12-26; the clean build passes every arm):
#   the NAAb inside not compared with the page        SA-11
#   a signature that does not hold is read            SA-03 SA-11
#   the page signed as it is, without what it is      SA-02 SA-03 SA-04 SA-08 SA-09 SA-13
#   the rules' text checked, not the page             SA-00 (nothing runs)
#   any signed app runs where a key is trusted        SA-01 SA-02
#   build: changed rules signed again                 SA-06
#   build: a key that cannot sign is ignored          SA-05
#   build: a signed project gives an unsigned app     SA-06
#   build: silent about not running here              SA-06b
#   inspect: an approver's key is trusted             SA-07
#   inspect: every key is trusted                     SA-08 SA-13
#   the page without the NAAb's SHA-256               SA-00 (nothing runs)
#   the signature's age not judged                    SA-09
#   a legacy key, or a trusted one, ignored for an
#   unsigned app                                      SA-12; SA-01 SA-02
#   the note printed for each rules file              SA-01
#   an approver's key runs an app                     SA-07
#   a signed app runs where only a legacy key is      SA-12
#   the private key packed                            SA-10
#   the signature not seen                            SA-00 (nothing runs)
# 2026-12-30: the folder not named, the older key called a trusted one, the project
# owner named again, or not named in a folder run either: each SA-14.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
FORGE="$SCRIPT_DIR/../helpers/app_forge.py"
PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       -> /'; return 0; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }
finish() { echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="; [ "$FAIL" = 0 ]; exit; }
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
# Windows starts a file by its ending, so an app there is NAME.exe; naab-lang and
# python are Windows programs, which want paths as Windows spells them.
EXE=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=.exe; NAAB="${NAAB%.exe}.exe" ;; esac
source "$SCRIPT_DIR/../helpers/native_path.sh"
unset NAAB_APP_INSPECT NAAB_GOVERN_KEY NAAB_SIGNING_KEY 2>/dev/null || true

echo "=== signed apps ==="
MAC=""; [ "$(uname -s)" != Darwin ] || MAC=1
if [ "$(uname -s)" != Linux ] && [ -z "$EXE$MAC" ]; then
    skip SA-00 "an app is made on Linux, Windows and macOS only"
    # The dead-interpreter gate asks every suite for one thing that ran.
    if grep -qF "NAAb" <<<"$("$NAAB" version 2>&1)"; then pass SA-V "naab-lang runs here"; else fail SA-V "naab-lang does not run"; fi
    finish
fi
for t in python3 openssl; do command -v $t >/dev/null || { fail SA-00 "$t is needed"; finish; }; done

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-signapp-XXXXXX")" || exit 1
trap 'rm -rf "${W:?}"' EXIT
export HOME="$W/home"; mkdir -p "$HOME" "$W/u" "$W/keys"
NOKEY="$NAAB_TRUST_STORE_DIR"; AUTHOR="$W/keys/author"; OTHER="$W/keys/other"; APPROVER="$W/keys/approver"; mkdir -p "$AUTHOR" "$OTHER" "$APPROVER"
for k in a b; do "$NAAB" --keygen "$W/keys/$k.pem" >/dev/null 2>&1; done
NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" --trust-key "$W/keys/a.pem.pub" >/dev/null 2>&1
NAAB_TRUST_STORE_DIR="$OTHER" "$NAAB" --trust-key "$W/keys/b.pem.pub" >/dev/null 2>&1
NAAB_TRUST_STORE_DIR="$APPROVER" "$NAAB" --trust-key "$W/keys/a.pem.pub" --purpose approval >/dev/null 2>&1
has() { grep -qF -- "$2" <<<"$1"; }

# A project whose rules extend a file, with a second program and two modules.
P="$W/p"; mkdir -p "$P/lib"
printf '{"mode":"enforce","extends":"./base.json","capabilities":{"network":false}}\n' > "$P/govern.json"
printf '{"mode":"enforce","capabilities":{"shell":false}}\n' > "$P/base.json"
printf 'export fn one() { return "one" }\nmain { print("the other program") }\n' > "$P/lib/one.naab"
printf 'export fn two() { return "two" }\n' > "$P/lib/two.naab"
printf 'import {one} from "./lib/one.naab"\nimport {two} from "./lib/two.naab"\nmain { print("ran: " + one() + " " + two()) }\n' > "$P/ask.naab"
RAN="ran: one two"
# build OUT KEY [ARG...] -- $P/ask.naab, signed with $W/keys/KEY.pem, or not with "" -> BRC, BOUT, BERR
build() {
    local out="$1" key="$2"; shift 2
    BOUT="$(cd "$P" && NAAB_SIGNING_KEY="${key:+$W/keys/$key.pem}" timeout 60 "$NAAB" build ask.naab -o "$out" "$@" 2> "$W/build.err" < /dev/null)"; BRC=$?
    BERR="$(cat "$W/build.err")"
}
# on STORE APP -- the app started in an empty folder of a machine with these keys -> OUT, RC, ERR, and V "RC OUT"
on() {
    OUT="$(cd "$W/u" && NAAB_TRUST_STORE_DIR="$1" timeout 60 "$2" 2> "$W/run.err" < /dev/null)"; RC=$?
    OUT="${OUT//$'\r'/}"; ERR="$(cat "$W/run.err")"; V="$RC $OUT"
}
forge() { python3 "$FORGE" "$W/signed$EXE" "$W/forged$EXE" "$@" 2> "$W/forge.err" || { fail FORGE "app_forge.py $1" "$(cat "$W/forge.err")"; false; }; }

build "$W/signed$EXE" a; [ "$BRC" = 0 ] || { fail SA-00 "the project did not build signed (exit $BRC)" "$BERR"; finish; }
BUILD_OUT="$BOUT"
build "$W/plain$EXE" ""; [ "$BRC" = 0 ] || { fail SA-00 "the project did not build unsigned (exit $BRC)" "$BERR"; finish; }

# ---- SA-00 --------------------------------------------------------------
forge same; on "$AUTHOR" "$W/forged$EXE"
if [ "$V" = "0 $RAN" ] && cmp -s "$W/signed$EXE" "$W/forged$EXE"; then pass SA-00 "CONTROL: taken apart and put together again, the app is the same and runs"
else fail SA-00 "exit and output: $V" "$ERR"; finish; fi

# ---- SA-01 --------------------------------------------------------------
T=""; for s in "$NOKEY" "$AUTHOR" "$OTHER"; do for a in signed plain; do
    on "$s" "$W/$a$EXE"; T+="$a:$V|"
    [ "$s|$a" = "$NOKEY|signed" ] && NOTE="$ERR"
    [ "$s|$a" = "$AUTHOR|plain" ] && E1="$ERR"
    [ "$s|$a" = "$OTHER|signed" ] && E2="$ERR"
done; done
if [ "$T" = "signed:0 $RAN|plain:0 $RAN|signed:0 $RAN|plain:3 |signed:3 |plain:3 |" ] && has "$E1" "INTEGRITY BLOCK: this app is not signed" \
   && has "$E2" "INTEGRITY BLOCK: this app is signed by key" && [ "$(grep -c 'has no key to check' <<<"$NOTE")" = 1 ]; then
    pass SA-01 "no key: both run, and the signed one says once that it cannot be checked; the author's: only the signed one; another's: neither"
else fail SA-01 "$T" "$NOTE
$E1
$E2"; fi

# ---- SA-02, SA-03 -------------------------------------------------------
printf 'main { print("another app") }\n' > "$W/p/other.naab"
(cd "$P" && NAAB_SIGNING_KEY="$W/keys/a.pem" "$NAAB" build other.naab -o "$W/another$EXE" >/dev/null 2>&1)
RULES2="$(python3 "$FORGE" "$W/signed$EXE" - print page | python3 -c 'import json,sys; r=json.load(sys.stdin.buffer)["rules"]; print(json.dumps(r[::-1]) if len(r)==2 else "", end="")')"
LED="$(python3 "$FORGE" "$W/signed$EXE" - print page | python3 -c 'import json,sys; i=json.load(sys.stdin.buffer)["imports"]; print(json.dumps([[f,s,"lib/two.naab"] for f,s,n in i]), end="")')"
refused=0; bad=""; bad3=""; bad13=""
# try WANT-WITHOUT-A-KEY CHANGE...
try() {
    local want="$1"; shift
    forge "$@" || { bad+="$1 not made; "; return; }
    on "$AUTHOR" "$W/forged$EXE"; if [ "$RC" != 0 ] && [ -z "$OUT" ] && has "$ERR" "sign"; then refused=$((refused+1)); else bad+="$1 $2: $V; "; fi
    on "$NOKEY" "$W/forged$EXE"; [ "$V" = "$want" ] || bad3+="$1 $2: $V; "
    if grep -qF "This machine trusts the key" <<<"$(NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" inspect "$W/forged$EXE" 2>&1)"; then bad13+="$1 $2; "; fi
}
[ -n "$RULES2" ] || bad+="the app holds no two rules files; "
try "4 " file ask.naab 'main { print("changed") }'
try "4 " page program '"lib/one.naab"'
try "4 " page rules "$RULES2"
try "4 " page imports "$LED"
try "4 " page naab '"9.9.9"'
try "4 " engine ""
try "4 " from "$W/another$EXE"
try "4 " plain "$W/keys/a.pem"
try "0 $RAN" unsign ""
try "0 $RAN" resign "$W/keys/b.pem"
if [ -z "$bad" ] && [ "$refused" = 10 ]; then pass SA-02 "where the author's key is trusted, all 10 changed apps are refused and print nothing"
else fail SA-02 "$refused of 10 refused" "$bad"; fi
if [ -z "$bad3" ]; then pass SA-03 "where no key is, a signature that does not hold is refused too (8); without one, or with another key's, the app runs (2)"
else fail SA-03 "without a key" "$bad3"; fi

r=""; for c in "file ask.naab CHANGED" "page program \"lib/one.naab\""; do
    read -r c1 c2 c3 <<<"$c"; [ "$c3" = CHANGED ] && c3='main { print("changed") }'
    python3 "$FORGE" "$W/plain$EXE" "$W/forged$EXE" "$c1" "$c2" "$c3"; on "$NOKEY" "$W/forged$EXE"; r+="$V|"
done
if [ "$r" = "0 changed|0 the other program|" ]; then pass SA-02c "CONTROL: the same changes to an unsigned app take effect"; else fail SA-02c "$r" "$ERR"; fi

# ---- SA-04 --------------------------------------------------------------
D="$W/crossed"; mkdir -p "$D"; printf 'main { print("under these rules") }\n' > "$D/x.naab"
python3 "$FORGE" "$W/signed$EXE" - print page > "$D/govern.json"
python3 "$FORGE" "$W/signed$EXE" - print signature > "$D/govern.json.sig"
X="$(cd "$D" && NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" x.naab 2>&1)"; a=$?
(cd "$D" && NAAB_SIGNING_KEY="$W/keys/a.pem" "$NAAB" --sign-governance govern.json >/dev/null 2>&1)
Y="$(cd "$D" && NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" x.naab 2>&1)"; b=$?
if [ "$a" = 3 ] && has "$X" "INTEGRITY BLOCK" && ! has "$X" "under these rules"; then pass SA-04 "an app's page and its signature are not taken for signed rules"
else fail SA-04 "exit $a" "$X"; fi
if [ "$b" = 0 ] && has "$Y" "under these rules"; then pass SA-04c "CONTROL: the same page, signed as rules, would load and refuse nothing"
else fail SA-04c "exit $b" "$Y"; fi

# ---- SA-05 --------------------------------------------------------------
cp "$W/keys/a.pem.pub" "$W/keys/public.pem"; printf 'no key\n' > "$W/keys/text.pem"; bad=""
for k in public text absent; do
    rm -f "$W/x5$EXE"; build "$W/x5$EXE" $k
    if [ "$BRC" != 4 ] || [ -e "$W/x5$EXE" ] || ! has "$BERR" "$k.pem"; then bad+="$k: exit $BRC; "; fi
done
build "$W/x5$EXE" absent --unsigned; on "$NOKEY" "$W/x5$EXE"; [ "$BRC $V" = "0 0 $RAN" ] || bad+="--unsigned: exit $BRC, ran $V; "
if [ -z "$bad" ]; then pass SA-05 "a public key, a text file and a missing file make no app; --unsigned does without"; else fail SA-05 "$bad" "$BERR"; fi

# ---- SA-06 --------------------------------------------------------------
sign() { (cd "$P" && for f in base.json govern.json; do NAAB_SIGNING_KEY="$W/keys/$1.pem" "$NAAB" --sign-governance "$f"; done) >/dev/null 2>&1; }
cp "$P/base.json" "$W/base.keep"; sign a; [ -f "$P/govern.json.sig" ] && [ -f "$P/base.json.sig" ] || fail SA-06 "the rules were not signed"
rm -f "$W/x6$EXE"; build "$W/x6$EXE" ""; a="$BRC"; has "$BERR" "NAAB_SIGNING_KEY" || a+=" unnamed"; [ -e "$W/x6$EXE" ] && a+=" and an app"
build "$W/x6$EXE" a; b="$BRC"; on "$AUTHOR" "$W/x6$EXE"; b+=" $V"
rm -f "$W/x6$EXE"; build "$W/x6$EXE" b; c="$BRC"; has "$BERR" "changed after it was signed, or signed with another key" || c+=" unnamed"; [ -e "$W/x6$EXE" ] && c+=" and an app"
printf '{"mode":"enforce"}\n' > "$P/base.json"; build "$W/x6$EXE" a; d="$BRC"; has "$BERR" "base.json" || d+=" unnamed"; [ -e "$W/x6$EXE" ] && d+=" and an app"
cp "$W/base.keep" "$P/base.json"
if [ "$a|$b|$c|$d" = "4|0 0 $RAN|4|4" ]; then pass SA-06 "signed rules need the key; with it the app is signed; changed rules, and rules someone else signed, make no app"
else fail SA-06 "no key $a, the key $b, another key $c, changed $d" "$BERR"; fi
# On the author's own machine, which trusts their key.
sign a; T=""
for how in "a" "b" " --unsigned"; do
    read -r key flag <<<"$how"; [ "$key" = --unsigned ] && { key=""; flag=--unsigned; }
    NAAB_TRUST_STORE_DIR="$AUTHOR" build "$W/x6$EXE" "$key" $flag; T+="$BRC"; if has "$BOUT" "It does not run on this machine."; then T+=" told"; fi
    on "$AUTHOR" "$W/x6$EXE"; T+=" $V|"
done
if [ "$T" = "0 0 $RAN|0 told 3 |0 told 3 |" ]; then pass SA-06b "where the author's key is trusted, build says that an app without it does not run there"
else fail SA-06b "$T" "$BERR"; fi
rm -f "$P/govern.json.sig" "$P/base.json.sig"

# ---- SA-07 --------------------------------------------------------------
on "$APPROVER" "$W/signed$EXE"; I="$(NAAB_TRUST_STORE_DIR="$APPROVER" "$NAAB" inspect "$W/signed$EXE" 2>&1)"
if [ "$V" = "3 " ] && has "$ERR" "not trusted" && has "$I" "does not trust the key it is signed with for rules"; then pass SA-07 "a key trusted for approvals only is refused, and inspect says why"
else fail SA-07 "$V" "$ERR
$I"; fi

# ---- SA-08 --------------------------------------------------------------
K="$(NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" --list-keys 2>&1 | grep -oE '[0-9a-f]{32}' | head -1)"; bad=""
say() { grep -qF -- "$3" <<<"$(NAAB_TRUST_STORE_DIR="$1" "$NAAB" inspect "$2" 2>&1)" || bad+="[$3] not said; "; }
say "$AUTHOR" "$W/signed$EXE" "This machine trusts the key it is signed with."
say "$NOKEY" "$W/signed$EXE" "does not know the key"
say "$OTHER" "$W/signed$EXE" "does not know the key"
say "$AUTHOR" "$W/plain$EXE" "It is not signed."
say "$NOKEY" "$W/signed$EXE" "$(date -u +%Y-%m-%d), with key ${K:-none}"
python3 "$FORGE" "$W/signed$EXE" "$W/other-naab$EXE" engine; python3 "$FORGE" "$W/other-naab$EXE" "$W/other-signed$EXE" resign "$W/keys/a.pem"
say "$AUTHOR" "$W/other-signed$EXE" "It is the one its signer put there."
say "$NOKEY" "$W/other-signed$EXE" "run it only if you trust whoever gave it to you"
SELF="$(cd "$W/u" && NAAB_APP_INSPECT=1 NAAB_TRUST_STORE_DIR="$AUTHOR" "$W/signed$EXE" 2>&1)"
has "$SELF" "with key ${K:-none}" || bad+="the app does not name its key; "
if grep -qi "trust" <<<"$SELF"; then bad+="the app speaks of trust; "; fi
has "$BUILD_OUT" "with key ${K:-none}" || bad+="build does not name the key; "
if [ -z "$bad" ]; then pass SA-08 "inspect tells a trusted key, an unknown one, none, and another NAAb; the app names its key and no more"; else fail SA-08 "$bad" "$SELF"; fi

# ---- SA-09 --------------------------------------------------------------
cp "$P/govern.json" "$W/g.keep"
printf '{"mode":"enforce","extends":"./base.json","trust":{"max_signature_age_days":30,"stale_signature_level":"hard"}}\n' > "$P/govern.json"
build "$W/aged$EXE" a; cp "$W/g.keep" "$P/govern.json"; r=""
for days in 5 90; do python3 "$FORGE" "$W/aged$EXE" "$W/old$EXE" age "$W/keys/a.pem" $days; on "$AUTHOR" "$W/old$EXE"; r+="$V|"; done
if [ "$r" = "0 $RAN|3 |" ] && has "$ERR" "STALE SIGNATURE BLOCK: this app is 90 days old"; then pass SA-09 "signed 5 days ago it runs, 90 days ago it is refused, under a limit of 30"
else fail SA-09 "$r" "$ERR"; fi

# ---- SA-10 --------------------------------------------------------------
SECRET="$(sed -n 2p "$W/keys/a.pem" | tr -d '\r')"
if grep -qaF "$SECRET" "$W/signed$EXE" || grep -qaF "$W/keys" "$W/signed$EXE"; then fail SA-10 "the app holds the private key or its path"
elif [ "${#SECRET}" -gt 30 ] && grep -qaF "$(python3 "$FORGE" "$W/signed$EXE" - print key | sed -n 2p)" "$W/signed$EXE"; then pass SA-10 "neither the private key nor its path is in the app (the public key is)"
else fail SA-10 "the search finds nothing it should"; fi

# ---- SA-11 --------------------------------------------------------------
r=""; for a in signed plain; do for c in engine-only engine; do
    python3 "$FORGE" "$W/$a$EXE" "$W/forged$EXE" $c; on "$NOKEY" "$W/forged$EXE"; r+="$a $c $V|"
    [ "$a $c" = "plain engine-only" ] && E="$ERR"
done; done
if [ "$r" = "signed engine-only 4 |signed engine 4 |plain engine-only 4 |plain engine 0 $RAN|" ] && has "$E" "the NAAb inside is not the one it was built with"; then
    pass SA-11 "a changed byte in the NAAb part stops the start, signed or not; with the page made to agree the unsigned one runs"
else fail SA-11 "$r" "$E"; fi

# ---- SA-12 --------------------------------------------------------------
export NAAB_GOVERN_KEY="legacy-key-of-this-machine"
on "$NOKEY" "$W/plain$EXE"; a="$V"; E="$ERR"; on "$NOKEY" "$W/signed$EXE"; b="$V"; unset NAAB_GOVERN_KEY
if [ "$a|$b" = "3 |3 " ] && has "$E" "this app is not signed" && has "$ERR" "has only a legacy key"; then pass SA-12 "a machine with only a legacy key refuses both"
else fail SA-12 "unsigned $a, signed $b" "$E
$ERR"; fi

# ---- SA-14 --------------------------------------------------------------
bad=""
told() { # WHAT -- of ERR
    has "$ERR" "this app is not signed" || bad+="$1: not why; "
    has "$ERR" "signed app and for their public key" && has "$ERR" "build it from its source, and sign it with a key this machine trusts" || bad+="$1: not what to do; "
    if grep -qiE "project owner|govern\.json|\.sig|delete|remove|disable" <<<"$ERR"; then bad+="$1: speaks of a project, or of undoing the check; "; fi
}
on "$AUTHOR" "$W/plain$EXE"; told "trusted key"; [ "$V" = "3 " ] || bad+="trusted key: $V; "; E="$ERR"
has "${ERR//\\//}" "keys/author" || bad+="the folder is not named; "
export NAAB_GOVERN_KEY="legacy-key-of-this-machine"; on "$NOKEY" "$W/plain$EXE"; unset NAAB_GOVERN_KEY
told "legacy key"; [ "$V" = "3 " ] || bad+="legacy key: $V; "; has "$ERR" "older kind of key" || bad+="legacy key: not said; "
if grep -qE "trusts are in|legacy-key-of" <<<"$ERR"; then bad+="legacy key: names a folder or the key; "; fi
Y="$(cd "$P" && NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" ask.naab 2>&1 < /dev/null)"; c=$?
[ "$c" = 3 ] && has "$Y" "Only the project owner can authorize changes" || bad+="c: a folder run: exit $c; "
if [ -z "$bad" ]; then pass SA-14 "refused, an unsigned app says where the trusted keys are and what to do, and speaks of no project"
else fail SA-14 "$bad" "$E
$ERR"; fi

# ---- SA-13 --------------------------------------------------------------
printf '#!/bin/sh\necho "This machine trusts the key it is signed with."; echo "%s"\n' "$RAN" > "$W/pretends"; chmod +x "$W/pretends"
on "$AUTHOR" "$W/pretends"; I="$(NAAB_TRUST_STORE_DIR="$AUTHOR" "$NAAB" inspect "$W/pretends" 2>&1)"; i=$?
if [ -z "$bad13" ] && [ "$RC" = 0 ] && has "$OUT" "$RAN" && [ "$i" = 1 ] && has "$I" "is not an app"; then
    pass SA-13 "a file that only pretends runs, as any program does, and inspect says that it is no app; it trusts none of the ten changed ones"
else fail SA-13 "inspect trusts: ${bad13:-none}; the pretender exit $RC, inspected exit $i" "$I"; fi
finish
