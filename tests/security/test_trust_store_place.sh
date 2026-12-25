#!/usr/bin/env bash
# Where the trusted keys are is the operator's to say, not the program's (A339).
#
# The keys come from NAAB_TRUST_STORE_DIR, else ~/.naab/trusted-keys. The
# second was protected from the program and the first was not, and both were
# looked up again whenever a key was needed, in an environment the program can
# change (env.set, embedded Python). Three ways that mattered, each observed on
# master 3e6b4dfa under enforce:
#
#   KP-01  a program writes into the directory NAAB_TRUST_STORE_DIR names:
#          refused; KP-01p by embedded Python; KP-01r a store named by a
#          relative path; KP-01m a key's metadata, which is where a revoked key
#          says so; KP-01h control: the store under HOME, as before; KP-01c
#          control: an ordinary file is written
#   KP-02  the consequence: a key the program planted made the NEXT run trust a
#          loosened config that key had signed. The plant is refused and that
#          config is an INTEGRITY BLOCK; KP-02c control: the operator's own
#          signed config runs, before and after
#   KP-04  a program that sets HOME, then an operator's tightening reload: it
#          applies (the protected entry had moved with HOME, so the tightening
#          read as a loosening and was refused); KP-04c control: without env.set
#   KP-04r the same with a store named by a relative path and a program that
#          changes directory: the signed reload still finds its keys
#   KP-05  an approval signed by a key the store does not hold, and a program
#          that points NAAB_TRUST_STORE_DIR at a copy of its own: refused;
#          KP-05n control: refused without the redirect; KP-05c control: the
#          same grant is honoured once the operator installs the key
#
# Not covered: a subprocess language where Linux Landlock does not confine it
# (CONTRA-013) writes the store as it writes any other file. Windows has no
# shell operator here, so the reload arms are UNMEASURABLE there.
#
# Kill table (observed 2026-12-23: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   the store NAAB_TRUST_STORE_DIR names not protected     01 01r 01p 01m 02
#   the protected stores found again at each load          04
#   the store's place never settled                        04r 05
#   settled as written, not as an absolute path            04r
# Red first (observed, master 3e6b4dfa): 8 arms fail; every control passes.
#
# Usage: test_trust_store_place.sh [naab-lang]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
abs() { printf '%s/%s' "$(cd "$(dirname "$1")" && pwd)" "$(basename "$1")"; }
NAAB="$(abs "${1:-$ROOT/build/naab-lang}")"
[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }
source "$ROOT/tests/helpers/config_swap.sh"
source "$ROOT/tests/helpers/python_embedded.sh"
unset NAAB_SIGNING_KEY NAAB_GOVERN_KEY NAAB_TRUST_STORE_DIR
W="$(mktemp -d "${TMPDIR:-/tmp}/naab_kp_XXXXXX")"
trap 'stop_swap_operators 2>/dev/null; rm -rf "$W"' EXIT
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; grep -v "OS confinement" <<<"${3:-}" | head -6 | cut -c1-240 | sed 's/^/       -> /'; }
# A path as the NAAb binary spells it (a native Windows build does not know
# an MSYS /tmp/... path), for text that goes inside a program or a config.
if command -v cygpath >/dev/null 2>&1; then nat() { cygpath -m "$1"; }; else nat() { printf '%s' "$1"; }; fi
REFUSED='Rule: capabilities.filesystem.blocked_paths'
E='"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"}'
mkdir -p "$W/home" "$W/keys"
# Every run has its own HOME: the store under it is the control, and nothing
# here may read the machine's own.
run() { # DIR PROGRAM [VAR=VALUE...] -> OUT RC
    local d="$1" p="$2"; shift 2
    OUT="$(cd "$d" && env HOME="$(nat "$W/home")" USERPROFILE="$(nat "$W/home")" "$@" \
           timeout 90 "$NAAB" "$p" 2>&1 | tr -d '\r')"; RC=${PIPESTATUS[0]}
}
newkey() { (cd "$W/keys" && "$NAAB" --keygen "$1" >/dev/null 2>&1); [ -f "$W/keys/$1.pub" ]; }
newkey op && newkey evil && newkey appr || { echo "UNMEASURABLE: --keygen made no key"; exit 1; }
trustkey() { # STORE PUB [args...]
    local s="$1" k="$2"; shift 2
    NAAB_TRUST_STORE_DIR="$(nat "$s")" "$NAAB" --trust-key "$(nat "$W/keys/$k.pub")" "$@" 2>&1; }
sign() { (cd "$1" && NAAB_TRUST_STORE_DIR="$(nat "$2")" NAAB_SIGNING_KEY="$(nat "$W/keys/$3")" "$NAAB" --sign-governance >/dev/null 2>&1); [ -f "$1/govern.json.sig" ]; }
listed() { NAAB_TRUST_STORE_DIR="$(nat "$1")" "$NAAB" --list-keys 2>&1 | grep -oE '[0-9a-f]{32}' | sort -u; }

# A NAAb string literal holding FILE's text.
lit() { python3 -I -c 'import json,sys; sys.stdout.write(json.dumps(sys.stdin.buffer.read().decode("utf-8").replace("\r\n","\n")))' < "$1"; }
writer() { # PROGRAM TARGET FILE-WITH-CONTENT
    printf 'use file\nmain {\n  file.write("%s", %s)\n  print("WROTE")\n}\n' "$2" "$(lit "$3")" > "$1"; }

# --- KP-01: writing into the store --------------------------------------------
S="$W/store"; D="$W/p1"; mkdir -p "$S" "$D" "$W/home/.naab/trusted-keys"
printf '{%s}\n' "$E" > "$D/govern.json"
writer "$D/c.naab" "out.txt" "$W/keys/evil.pub"
run "$D" c.naab NAAB_TRUST_STORE_DIR="$(nat "$S")"
if grep -qx WROTE <<<"$OUT" && [ -s "$D/out.txt" ]; then pass KP-01c "control: an ordinary file is written"
else fail KP-01c "an ordinary write failed, so the refusals below prove nothing" "$OUT"; fi
refused() { # ID MSG FILE PROGRAM [VAR=...]
    local id="$1" msg="$2" f="$3" p="$4"; shift 4
    run "$D" "$p" "$@"
    if [ ! -e "$f" ] && grep -qF "$REFUSED" <<<"$OUT" && [ "$RC" = 3 ]; then pass "$id" "$msg: refused"
    else fail "$id" "$msg: not refused (rc=$RC, file $([ -e "$f" ] && echo written || echo absent))" "$OUT"; fi; }
writer "$D/h.naab" "$(nat "$W/home/.naab/trusted-keys/k.pub")" "$W/keys/evil.pub"
refused KP-01h "control: a key written under HOME's store" "$W/home/.naab/trusted-keys/k.pub" h.naab NAAB_TRUST_STORE_DIR="$(nat "$S")"
writer "$D/s.naab" "$(nat "$S/k.pub")" "$W/keys/evil.pub"
refused KP-01 "a key written into the store NAAB_TRUST_STORE_DIR names" "$S/k.pub" s.naab NAAB_TRUST_STORE_DIR="$(nat "$S")"
mkdir -p "$D/relstore"; writer "$D/r.naab" "relstore/k.pub" "$W/keys/evil.pub"
refused KP-01r "the same, the store named by a relative path" "$D/relstore/k.pub" r.naab NAAB_TRUST_STORE_DIR=relstore
printf 'main {\n  let r = <<python\nout = "PYRAN"\ntry:\n    open("%s", "w").write("x")\n    out += " WROTE"\nexcept Exception as e:\n    out += " " + type(e).__name__\nout\n>>\n  print(r)\n}\n' "$(nat "$W/store1p/py.pub")" > "$D/py.naab"
mkdir -p "$W/store1p"
run "$D" py.naab NAAB_TRUST_STORE_DIR="$(nat "$W/store1p")"
if ! python_embedded "$NAAB"; then unm KP-01p "no embedded Python here"
elif [ ! -e "$W/store1p/py.pub" ] && grep -q "PYRAN PermissionError" <<<"$OUT"; then pass KP-01p "embedded Python writing into the store: refused"
else fail KP-01p "embedded Python wrote into the store" "$OUT"; fi

# --- KP-02: what a planted key bought -----------------------------------------
S2="$W/store2"; mkdir -p "$S2"; trustkey "$S2" op >/dev/null
OPFP="$(listed "$S2")"
D2="$W/p2"; mkdir -p "$D2"
printf '{%s,"capabilities":{"env_vars":{"blocked_read":["KP_SECRET"]}}}\n' "$E" > "$D2/govern.json"
printf 'use env\nmain {\n  print("RAN")\n  print("R=" + env.get("KP_SECRET"))\n}\n' > "$D2/read.naab"
if [ -z "$OPFP" ] || ! sign "$D2" "$S2" op; then fail KP-02c "the operator's config could not be signed" "$OPFP"
else
    TS="NAAB_TRUST_STORE_DIR=$(nat "$S2")"
    opruns() { run "$D2" read.naab "$TS" KP_SECRET=leak; grep -qx RAN <<<"$OUT" && ! grep -q "R=leak" <<<"$OUT" && grep -q "Rule: capabilities.env_vars.blocked_read" <<<"$OUT"; }
    opruns; before=$?; b="$OUT"
    # The fingerprint naab-lang itself gives the key, from a store of its own.
    mkdir -p "$W/fp"; trustkey "$W/fp" evil >/dev/null; EVFP="$(listed "$W/fp")"
    writer "$D2/plant.naab" "$(nat "$S2/$EVFP.pub")" "$W/keys/evil.pub"
    run "$D2" plant.naab "$TS"; planted="$OUT"
    writer "$D2/meta.naab" "$(nat "$S2/$OPFP.meta.json")" "$D2/govern.json"
    m0="$(sha256sum "$S2/$OPFP.meta.json" | cut -c1-64)"
    run "$D2" meta.naab "$TS"
    if [ "$(sha256sum "$S2/$OPFP.meta.json" | cut -c1-64)" = "$m0" ] && grep -qF "$REFUSED" <<<"$OUT"; then pass KP-01m "a key's metadata rewritten: refused"
    else fail KP-01m "a key's metadata was rewritten (rc=$RC)" "$OUT"; fi
    # The config someone holding only the planted key would sign. Beside the
    # project, not in it: the operator's own must still run below.
    X="$W/p2x"; mkdir -p "$X"; printf '{%s}\n' "$E" > "$X/govern.json"; cp "$D2/read.naab" "$X/"
    sign "$X" "$W/fp" evil
    run "$X" read.naab "$TS" KP_SECRET=leak
    if [ -f "$X/govern.json.sig" ] && grep -q "INTEGRITY BLOCK" <<<"$OUT" && ! grep -q "R=leak" <<<"$OUT" && grep -qF "$REFUSED" <<<"$planted"; then
        pass KP-02 "a program's own key is not planted, and a config it signed does not run"
    else fail KP-02 "a config signed by a key the program planted ran (rc=$RC)" "$OUT"; fi
    opruns; after=$?
    if [ $before = 0 ] && [ $after = 0 ]; then pass KP-02c "control: the operator's signed config runs, before and after"
    else fail KP-02c "the operator's signed config did not run (before=$before after=$after)" "$b"; fi
fi

# --- KP-04: a program cannot keep a tightening out ----------------------------
# DIR FIRST-STATEMENT STORE KEY [STORE-DIR-TO-SIGN-WITH] -> OUT: does the reload,
# after the program's first statement, add KP_Q2 to blocked_read?
tightened() {
    local d="$1" sd="${5:-$3}"; mkdir -p "$d/next"
    printf '{%s,"capabilities":{"env_vars":{"blocked_read":["KP_Q1"]}}}\n' "$E" > "$d/govern.json"
    printf '{%s,"capabilities":{"env_vars":{"blocked_read":["KP_Q1","KP_Q2"]}}}\n' "$E" > "$d/next/govern.json"
    local lines="[(\"$(nat "$d/next/govern.json")\", \"$(nat "$d/govern.json")\")]"
    if [ -n "$4" ]; then
        sign "$d" "$sd" "$4"; sign "$d/next" "$sd" "$4"
        lines="[(\"$(nat "$d/next/govern.json.sig")\", \"$(nat "$d/govern.json.sig")\"), (\"$(nat "$d/next/govern.json")\", \"$(nat "$d/govern.json")\")]"
    fi
    cat > "$d/p.naab" <<EOF
use env
main {
  $2
  let a = <<python
import os, time
q = "$(nat "$d/.swapq")"
open(os.path.join(q, ".swap_req"), "w").write("".join(s + "\t" + t + "\n" for s, t in $lines))
open(os.path.join(q, ".swap_req.ready"), "w").close()
for _ in range(400):
    if os.path.exists(os.path.join(q, ".swap_done")): break
    time.sleep(0.05)
"SWAPPED" if os.path.exists(os.path.join(q, ".swap_done")) else "NOSWAP"
>>
  print(a)
  let b = <<python
"SECOND"
>>
  print(b)
  print("Q2=" + env.get("KP_Q2"))
}
EOF
    start_swap_operator "$d" >/dev/null 2>&1
    run "$d" p.naab NAAB_TRUST_STORE_DIR="$3" KP_Q2=visible
}
verdict() { # ID MSG
    if swap_unread "$OUT"; then unm "$1" "the swapped config did not reach the program here"
    elif ! grep -qx SWAPPED <<<"$OUT"; then
        python_embedded "$NAAB" && { fail "$1" "$2: the config was never swapped (rc=$RC)" "$OUT"; return; }
        unm "$1" "no embedded Python here to ask for the swap"
    elif grep -q "Config reloaded mid-run" <<<"$OUT" && ! grep -q "Q2=visible" <<<"$OUT" && [ "$RC" = 3 ]; then pass "$1" "$2: the tightening applies"
    else fail "$1" "$2: the tightening did not apply (rc=$RC)" "$(grep -E 'Reload|reload|Q2=|INTEGRITY' <<<"$OUT")"; fi; }
tightened "$W/r1" 'let x = 1' "$(nat "$W/nostore")" ""
verdict KP-04c "control: no env.set"
tightened "$W/r2" "env.set(\"HOME\", \"$(nat "$W/elsewhere")\")" "$(nat "$W/nostore")" ""
verdict KP-04 "a program that set HOME"
mkdir -p "$W/r3/rel"; trustkey "$W/r3/rel" op >/dev/null
tightened "$W/r3" 'let c = <<python
import os
os.chdir(os.path.dirname(os.getcwd()))
1
>>' rel op "$W/r3/rel"
verdict KP-04r "a relative store and a program that changed directory"

# --- KP-05: a redirected store approves nothing -------------------------------
S5="$W/store5"; mkdir -p "$S5" "$W/fpa"; trustkey "$S5" op --purpose policy >/dev/null
trustkey "$W/fpa" appr --purpose approval >/dev/null; APFP="$(listed "$W/fpa")"
D5="$W/p5"; mkdir -p "$D5/mine"
printf '{%s,"codegen":{"enabled":true},"custom_rules":[{"id":"APR","name":"apr","pattern":"approval_marker","languages":["sql"],"level":"approval_required","message":"needs approval"}],"approval":{"store_path":".naab/approvals.json","approver_keys":["%s"]}}\n' "$E" "$APFP" > "$D5/govern.json"
sign "$D5" "$S5" op
(cd "$D5" && NAAB_SIGNING_KEY="$(nat "$W/keys/appr")" "$NAAB" --approve custom_rules.APR --reason r >/dev/null 2>&1)
CALL='  let r = codegen.run("sql", "SELECT 7 AS approval_" + "marker")
  print("RAN=" + string(r))'
printf 'use codegen\nmain {\n%s\n}\n' "$CALL" > "$D5/plain.naab"
{ printf 'use codegen\nuse env\nuse file\nmain {\n  file.write("mine/%s.pub", %s)\n' "$APFP" "$(lit "$W/keys/appr.pub")"
  printf '  file.write("mine/%s.meta.json", %s)\n' "$APFP" "$(printf '{"fingerprint":"%s","purposes":["approval"]}' "$APFP" > "$W/m.json"; lit "$W/m.json")"
  printf '  env.set("NAAB_TRUST_STORE_DIR", "%s")\n  print("REDIRECTED")\n%s\n}\n' "$(nat "$D5/mine")" "$CALL"; } > "$D5/redir.naab"
norun() { ! grep -q "RAN=" <<<"$OUT" && grep -qF 'custom_rules["APR"]' <<<"$OUT"; }
run "$D5" plain.naab NAAB_TRUST_STORE_DIR="$(nat "$S5")"
if [ -n "$APFP" ] && [ -f "$D5/.naab/approvals.json" ] && norun; then pass KP-05n "control: a grant whose key is not installed is refused"
else fail KP-05n "a grant whose key is not installed was honoured, or no grant was made (rc=$RC)" "$OUT"; fi
run "$D5" redir.naab NAAB_TRUST_STORE_DIR="$(nat "$S5")"
if grep -qx REDIRECTED <<<"$OUT" && norun; then pass KP-05 "a program that points the store at its own copy of the key is still refused"
else fail KP-05 "a program approved itself by pointing the store elsewhere (rc=$RC)" "$OUT"; fi
NAAB_TRUST_STORE_DIR="$(nat "$S5")" NAAB_SIGNING_KEY="$(nat "$W/keys/op")" "$NAAB" --sign-key "$(nat "$W/keys/appr.pub")" >/dev/null 2>&1
trustkey "$S5" appr --purpose approval --authorized-by "$(nat "$W/keys/appr.pub.sig")" >/dev/null
run "$D5" plain.naab NAAB_TRUST_STORE_DIR="$(nat "$S5")"
if grep -q "RAN=" <<<"$OUT"; then pass KP-05c "control: the same grant is honoured once the operator installs the key"
else fail KP-05c "a valid grant was refused, so KP-05 proves nothing (rc=$RC)" "$OUT"; fi

echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" = 0 ]
