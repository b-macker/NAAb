#!/usr/bin/env bash
# ============================================================
# test_agent_handle_limit.sh -- exposure_tracking.max_unique_agents counts
# agent handles at both of its sites (A243, Bundle 23 PR 1)
#
# THE DEFECT (observed on master 62ed81e8)
#
# agent.create() compared every handle ever made (s_trackers.size()) with the
# limit, while checkAdmission() -- run before each send -- compared the
# number of distinct config NAMES that had acted (unique_agents_). The two
# disagree whenever one config has several handles. Create's count is the
# stricter, so the admission check could only let through what create would
# refuse: reachable after a reload lowers the limit below the handles already
# made, when admission (one name) kept sending.
#
# THE FIX (the owner's decision of 2026-11-29: handles, both sites)
#
# agent.create() reports each handle to the engine (noteAgentHandleCreated())
# and both sites read that one count; nothing loosens.
#
#   AH-00  CONTROL: three handles of one config under a limit of 3 all send
#   AH-01  limit 2: a third handle of ONE config is refused at agent.create
#   AH-02  limit 2: a third DISTINCT config is refused the same way (control:
#          the count is handles, not names, on both shapes)
#   AH-03  three handles made under 3; a reload lowers the limit to 2; the next
#          send is refused by admission (master: admission counted one name
#          and sent)
#   AH-03c CONTROL: the same reload with the limit left at 3 is accepted and
#          the send goes through (the swap and the reload happen; admission
#          refuses nothing by itself)
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-11-29 on the default build):
#   H1 checkAdmission() counts names again (unique_agents_)  -> AH-03
#   H2 agentCreate() does not report the handle               -> AH-01, AH-02, AH-03
#   H3 admission refuses at >= instead of >                  -> AH-00 (the suite
#      stops at its failed control, so AH-03c does not run)
# On master 62ed81e8: AH-03 red; the others green (observed).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-$SCRIPT_DIR/../../build/naab-lang}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/config_swap.sh"
setup_isolated_trust
STUB_PORT=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
TEST_TMP=$(mktemp -d "${TMPDIR:-/tmp}/naab_handlelim_XXXXXX")
cleanup() { stop_stub 2>/dev/null; stop_swap_operators; teardown_isolated_trust; rm -rf "$TEST_TMP"; }
trap cleanup EXIT

PASS=0; FAIL=0; UNM=0; SKIPPED=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }
unm()  { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }
skip() { SKIPPED=$((SKIPPED+1)); echo "  SKIP [$1] $2"; }
# AH-03/AH-03c swap govern.json mid-run. On Windows the swap does not reach the
# engine's reload (build-windows, 7cc60de6: the swap ran, no reload followed),
# as every mid-run swap suite there finds -- 0304af3a: "requires POSIX file
# semantics (replace-while-open)"; test_agent_addition_ratchet.sh and
# test_reload_rejection_message.sh skip the same way. Skipped, not passed.
IS_WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) IS_WINDOWS=1 ;; esac
[ -n "${WINDIR:-}" ] && IS_WINDOWS=1
echo "=== test_agent_handle_limit.sh ==="
if [ ! -x "$NAAB" ]; then echo "  UNMEASURABLE: naab-lang not built"; exit 1; fi
export FAKE_KEY_AHL="fake-key-handlelimit"

"$NAAB" --keygen "$TEST_TMP/k.pem" >/dev/null 2>&1
"$NAAB" --trust-key "$TEST_TMP/k.pem.pub" >/dev/null 2>&1
export NAAB_SIGNING_KEY="$TEST_TMP/k.pem"
sign_dir() { (cd "$1" && NAAB_SIGNING_KEY="$NAAB_SIGNING_KEY" "$NAAB" --sign-governance >/dev/null 2>&1) || true; }

# mkcfg PATH LIMIT AGENTS(space-separated) [DESCRIPTION]
mkcfg() {
    python3 - "$1" "$2" "$3" "${4:-}" "$STUB_PORT" <<'PY'
import json, sys
p, limit, names, desc, port = sys.argv[1], int(sys.argv[2]), sys.argv[3].split(), sys.argv[4], sys.argv[5]
agents = {n: {"provider": "gemini", "model": "stub-model", "api_base": "http://127.0.0.1:" + port,
              "api_key_env": "FAKE_KEY_AHL", "max_tokens": 50, "retry": {"max_attempts": 1}}
          for n in names}
cfg = {"mode": "enforce", "security": {"sandbox_level": "elevated"},
       "languages": {"allowed": ["python"]}, "capabilities": {"shell": {"enabled": True}},
       "exposure_tracking": {"enabled": True, "max_unique_agents": limit, "level": "hard"},
       "agents": agents}
if desc:
    cfg["description"] = desc
json.dump(cfg, open(p, "w"), indent=1)
PY
}
# run_prog DIR -> RC OUT
run_prog() { RC=0; OUT=$(cd "$1" && timeout 90s "$NAAB" run t.naab 2>&1) || RC=$?; }
start_stub_in() {  # $1 = dir
    printf '{"responses": [{"content": "ok"}]}\n' > "$1/fixture.json"
    start_stub "$1/fixture.json" "$1"
}

# ---- AH-00 / AH-01 / AH-02: the create site ---------------------------------------
create_prog() {  # agent names to create, then each sends once
    {
        echo 'use agent'
        echo 'main {'
        echo '    let hs = []'
        for n in "$@"; do echo "    hs = hs + [agent.create(\"$n\")]"; done
        echo '    print("CREATED=" + string(len(hs)))'
        echo '    let sent = 0'
        echo '    for h in hs { agent.send(h, "go"); sent = sent + 1 }'
        echo '    print("SENT=" + string(sent))'
        echo '}'
    }
}
D="$TEST_TMP/ah00"; mkdir -p "$D"
if ! start_stub_in "$D"; then unm AH-00 "the agent stub did not start"; echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1; fi
mkcfg "$D/govern.json" 3 "w"; sign_dir "$D"; create_prog w w w > "$D/t.naab"; run_prog "$D"; stop_stub
if [ "$RC" = 0 ] && grep -q '^SENT=3' <<<"$OUT"; then pass AH-00 "CONTROL: three handles of one config under a limit of 3 all send"
else fail AH-00 "the harness does not create and send; nothing below can be read" "rc=$RC $(head -c 300 <<<"$OUT")"
     echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable"; exit 1; fi

D="$TEST_TMP/ah01"; mkdir -p "$D"; start_stub_in "$D"
mkcfg "$D/govern.json" 2 "w"; sign_dir "$D"; create_prog w w w > "$D/t.naab"; run_prog "$D"; stop_stub
if [ "$RC" = 3 ] && ! grep -q '^CREATED' <<<"$OUT" && grep -q 'max agent count reached' <<<"$OUT"; then
    pass AH-01 "limit 2: a third handle of one config is refused at agent.create"
else fail AH-01 "the third handle of one config was made" "rc=$RC $(grep -E 'CREATED|count' <<<"$OUT" | head -2 | tr '\n' ' ')"; fi

D="$TEST_TMP/ah02"; mkdir -p "$D"; start_stub_in "$D"
mkcfg "$D/govern.json" 2 "w x y"; sign_dir "$D"; create_prog w x y > "$D/t.naab"; run_prog "$D"; stop_stub
if [ "$RC" = 3 ] && ! grep -q '^CREATED' <<<"$OUT" && grep -q 'max agent count reached' <<<"$OUT"; then
    pass AH-02 "limit 2: a third distinct config is refused the same way"
else fail AH-02 "the third config was made" "rc=$RC $(grep -E 'CREATED|count' <<<"$OUT" | head -2 | tr '\n' ' ')"; fi

# ---- AH-03 / AH-03c: the admission site, after a reload lowers the limit -------------
reload_case() {  # $1=dir $2=new limit $3=new description
    D="$1"; mkdir -p "$D/next"
    start_stub_in "$D" || return 1
    mkcfg "$D/govern.json" 3 "w"; sign_dir "$D"
    mkcfg "$D/next/govern.json" "$2" "w" "$3"; sign_dir "$D/next"
    cat > "$D/t.naab" <<EOF
use agent
main {
    let a = agent.create("w")
    let b = agent.create("w")
    let c = agent.create("w")
    print("CREATED=3")
    let r = <<python
import os, time
def _swap(src, dst):
    if os.path.exists(".swapq/.swap_done"):
        os.remove(".swapq/.swap_done")
    with open(".swapq/.swap_req", "w") as f:
        f.write(src + "\t" + dst + "\n")
    open(".swapq/.swap_req.ready", "w").close()
    for _ in range(1200):
        if os.path.exists(".swapq/.swap_done"):
            return
        time.sleep(0.05)
    raise RuntimeError("config swap operator did not respond")
time.sleep(1.1)
_swap("$D/next/govern.json.sig", "$D/govern.json.sig")
_swap("$D/next/govern.json", "$D/govern.json")
print("swapped")
>>
    print(r)
    try {
        let s = agent.send(a, "go")
        print("SENT=" + s.get("content"))
    } catch (e) {
        print("CAUGHT=" + string(e))
    }
}
EOF
    start_swap_operator "$D"
    run_prog "$D"; stop_stub
}
if [ "$IS_WINDOWS" -eq 1 ]; then
    skip AH-03c "mid-run file swap requires POSIX file semantics (UNMEASURABLE on Windows)"
    skip AH-03 "mid-run file swap requires POSIX file semantics (UNMEASURABLE on Windows)"
else
    reload_case "$TEST_TMP/ah03c" 3 "same limit, cosmetic edit"
    CONTROL_OK=0
    if [ "$RC" = 0 ] && grep -q '^swapped' <<<"$OUT" && grep -q 'reloaded mid-run' <<<"$OUT" && grep -q '^SENT=ok' <<<"$OUT"; then
        pass AH-03c "CONTROL: an accepted reload at the same limit lets the send through"; CONTROL_OK=1
    else fail AH-03c "the swap or the reload did not happen, or admission refused by itself" "rc=$RC $(grep -E 'swapped|reload|SENT|CAUGHT|rror' <<<"$OUT" | head -4 | cut -c1-140 | tr '\n' ' ')"; fi
    if [ "$CONTROL_OK" -eq 0 ]; then
        unm AH-03 "its control AH-03c failed: no accepted reload, so a send that went through says nothing about admission"
    else
        reload_case "$TEST_TMP/ah03" 2 "limit lowered to 2"
        if [ "$RC" = 3 ] && grep -q 'reloaded mid-run' <<<"$OUT" && ! grep -q '^SENT=' <<<"$OUT" && grep -qi 'admission denied' <<<"$OUT"; then
            pass AH-03 "a reload lowers the limit below the handles made; admission refuses the next send"
        else fail AH-03 "admission let a send through with more handles than the limit" "rc=$RC $(grep -E 'reload|SENT|CAUGHT|dmission' <<<"$OUT" | head -4 | cut -c1-140 | tr '\n' ' ')"; fi
    fi
fi

echo "Result: $PASS passed, $FAIL failed, $UNM unmeasurable, $SKIPPED skipped"
[ "$FAIL" -eq 0 ] && [ "$UNM" -eq 0 ]
