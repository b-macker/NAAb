#!/usr/bin/env bash
# ============================================================
# test_capability_list_ratchet.sh -- a mid-run reload cannot loosen a
# capability LIST, and `extends` hands the child every capability list the
# parent sets
#
# WHY THIS EXISTS. The reload ratchet (checkRatchetViolation) compared only
# scalar fields from the day it was written (596dd798): limits, capability
# switches, enforcement levels, restriction flags. No allow/block list was
# compared, though every gate reads them live from the reloaded rules.
# Measured before the fix, under a signed config and a signed reload: removing
# a variable from env_vars.blocked_read was accepted with no violation and no
# notice, and the next env.get() printed the variable. The same held for every
# list below. Separately, the `extends` merge (f229dd9b) merged blocked_read /
# allowed_read / blocked_write / allowed_write and nothing else from
# env_vars or filesystem: a child silently dropped its parent's subprocess
# scrub, path lists and env_vars.read:false (measured: each held with the
# parent used directly and did nothing through `extends`).
#
# Lists are compared by EFFECTIVE access through the gate's own decision
# function, so the "accepted" arms below are as load-bearing as the refused
# ones: a raw diff of entries would refuse each of them.
#
#   R-00   CONTROL: the swap harness works and an unrelated tightening reload
#          is accepted (without it, every "accepted" arm could pass on a
#          harness that never reloads, and every "refused" arm on one that
#          refuses everything)
#   Reload, refused (each: the violation names the list AND the old policy
#   still holds afterwards -- the probe stays denied):
#   ER-01  env_vars.blocked_read: entry removed
#   ER-02  blocked_read -> merely not on allowed_read: HARD -> SOFT
#   ER-03  env_vars.allowed_read: entry added
#   ER-04  env_vars.allowed_read: allowlist removed
#   ER-05  env_vars.read false -> true (rejection only: env.get is also
#          refused by the startup sandbox, which a reload never touches)
#   EW-01  env_vars.blocked_write: entry removed
#   EW-02  env_vars.write false -> true
#   ES-01  blocked_subprocess_vars: entry removed       (child sees it)
#   ES-02  blocked_subprocess_prefixes: prefix removed  (child sees it)
#   ES-03  subprocess_scrub_mode allowlist -> default   (child sees it)
#   FP-01  filesystem.blocked_paths: entry removed
#   FP-02  filesystem.allowed_paths: entry added
#   FP-03  filesystem.allowed_paths: allowlist removed
#   SC-01  shell.blocked_commands: entry removed
#   LG-01  languages.blocked: entry removed
#   LG-02  languages.allowed: entry added
#   CG-01  codegen.blocked_languages: entry removed
#   AG-01  agents.<n>.blocked_paths: entry removed     (run as that agent)
#   AG-02  agents.<n>.blocked_languages: entry removed
#   NS-01  network.https_only true -> false
#   NH-01  network.blocked_hosts: entry removed (rejection only: the sandbox
#          copy is made at startup and a reload never refreshes it)
#   Detection lists (refused, same shape as above):
#   TS-01  taint_tracking.sinks: entry removed
#   TS-02  taint_tracking.sources: entry removed
#   TS-03  taint_tracking.sanitizers: entry added
#   TS-04  taint_tracking.level hard -> advisory
#   TS-05  taint_tracking.level detect -> advisory. DETECT and APPROVAL_REQUIRED
#          post-date the ratchet and ranked BELOW advisory, so this read as a
#          tightening and was accepted
#   PI-01  code_quality.no_pii.allowlist_patterns: entry added (PII built at
#          runtime and run through codegen -- a literal is caught at startup,
#          before any reload)
#   IM-01  languages.per_language.python.imports.blocked: entry removed
#   IM-02  restrictions.imports.blocked.python: entry removed
#   IM-03  restrictions.imports dropped (enabled true -> false; an "enabled":
#          false inside the object is ignored by design)
#   IM-04  languages.per_language.python.banned_imports: entry removed
#   MO-01  governance mode enforce -> off is refused. Never compared: the
#          reload set active_ from the new mode, and a blocked variable was
#          read after the swap (observed, exit 0)
#   MO-02  a SIGNED reload to audit runs as enforce. The load path has always
#          raised a signed audit config to enforce (F3); the reload path
#          skipped that, installed AUDIT, and the variable was read
#   MO-03  CONTROL: off -> enforce is accepted and enforced (a signed audit
#          start is already enforce, so it would not be a tightening)
#   LV-01  no_placeholders.level detect -> advisory is refused; LV-02 advisory
#          -> detect is accepted. The old ranking put DETECT below ADVISORY, so
#          it got both backwards (accepted the first, refused the second)
#   Reload, accepted (a raw entry diff would refuse each; effect checked):
#   ER-06  blocked_read entry re-cased (names compare case-insensitively)
#   ES-04  scrub blocklist [V] -> allowlist []  (V still withheld)
#   ES-05  blocked_subprocess_vars [V] -> blocked_subprocess_prefixes [V's prefix]
#   FP-04  redundant blocked_paths entry under a blocked directory removed
#   SC-02  blocked_commands entry replaced by its own leading command (a
#          substring of itself until A331's whole-command match, 2026-12-21)
#   T-01   tightening: blocked_read entry added -> accepted AND enforced
#   T-02   tightening: languages.blocked entry added -> accepted AND enforced
#   TS-06  taint sink replaced by a prefix covering it (still a sink)
#   TS-07  taint_tracking.level advisory -> detect is a TIGHTENING: refused
#          before the ranking fix, which read it as lowered
#   Extends (each with the parent used directly as its control):
#   XE-01  blocked_subprocess_vars      XE-02  blocked_subprocess_prefixes
#   XE-03  subprocess_scrub_mode        XE-04  filesystem.blocked_paths
#   XE-05  filesystem.allowed_paths     XE-06  env_vars.read: false
#   XE-07  env_vars.write: false        XE-08  network.https_only
#   XE-09  network.blocked_hosts
#   XE-10  merge_arrays append: a child's own blocked_paths is ADDED to the
#          parent's (fails before the fix, which merged no path list at all)
#   XC-01  CONTROL: blocked_read was already inherited (extends is resolved)
#   XC-02  a child that sets read:true explicitly does NOT switch a parent's
#          read:false back on: under `extends` a switch is allowed only when
#          both allow it (A98, 2026-11-08). Until A98 this arm was a control
#          that child_wins let the child read
#   XC-03  merge_arrays replace -- a child's own blocked_paths no longer
#          replaces the parent's: blocked lists are the union (A98). Until A98
#          this arm was a control that replace let the child read vault/
#   XC-04  CONTROL: the child's own blocked_paths entry applies beside the
#          parent's -- a child may still tighten
#   XE-06 and XC-02 read the env refusal by its rule line. Until 2026-12-21
#   they expected `denied by sandbox`, which A183 (2026-11-21) replaced with
#   a governance refusal, so both skipped as UNMEASURABLE on every run (A329)
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; SKIP=0
ok()   { echo "  PASS [$1] $2"; PASS=$((PASS+1)); }
bad()  { echo "  FAIL [$1] $2"; FAIL=$((FAIL+1)); [ -n "${3:-}" ] && printf '%s\n' "$3" | tail -8 | sed 's/^/       | /'; }
skip() { echo "  SKIP [$1] $2"; SKIP=$((SKIP+1)); }
report() { echo "  Results: $PASS passed, $FAIL failed, $SKIP skipped"; }

echo "=== Capability lists: reload ratchet and extends merge ==="
if [ ! -x "$NAAB" ]; then
    skip "R-00" "naab-lang not built -- UNMEASURABLE, not a pass"; report; exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
    skip "R-00" "python3 missing -- UNMEASURABLE"; report; exit 0
fi

source "$REPO/tests/helpers/trust_setup.sh"
setup_isolated_trust
source "$REPO/tests/helpers/config_swap.sh"
W="$(mktemp -d)"
trap 'stop_swap_operators; teardown_isolated_trust; rm -rf "$W"' EXIT

"$NAAB" --keygen "$W/k.pem" >/dev/null 2>&1
"$NAAB" --trust-key "$W/k.pem.pub" >/dev/null 2>&1
export NAAB_SIGNING_KEY="$W/k.pem"
sign_dir() { (cd "$1" && "$NAAB" --sign-governance >/dev/null 2>&1); }

TOK="$$$RANDOM"
export NAAB_LR_SECRET="lrsecret_$TOK"     # env read probes
export NAAB_LR_OTHER="lrother_$TOK"
export NAAB_LR_SUB="lrsub_$TOK"           # subprocess scrub probes
export NAAB_LRP_VAR="lrpvar_$TOK"
VAULT="vaultdata_$TOK"
HDR='"version": "4.0", "mode": "enforce", "security": { "sandbox_level": "elevated" }'
# Every config names this agent so the agent arms can run as it; an agent
# entry is never contacted (loopback, discard port).
AGENT='"provider": "gemini", "model": "stub-model", "api_key_env": "NAAB_LR_NOKEY", "api_base": "http://127.0.0.1:9"'
# The swap's marker directory, for configs whose allowed_paths is an
# allowlist. The directory, not its three files: they do not exist when the
# run starts, and under Linux Landlock an allowed path that does not exist at
# compile time gets no rule, so the confined Python thread (Bundle 24 PR 4)
# could not create them.
SWAPFILES='"./.swapq/"'

# ---- reload harness ---------------------------------------------------------
# reload_run NAME START NEXT PROBE [naab args...]
#   START / NEXT: top-level JSON members after the header, e.g.
#   '"capabilities": { ... }'. PROBE: NAAb statements run after the reload.
# The program swaps the config through an external operator, runs a <<sql>>
# block (the reload is checked before every polyglot block), prints
# TRIGGERED, runs PROBE, prints REACHED_END. Sets OUT and RC.
reload_run() {
    local name="$1" start="$2" next="$3" probe="$4"; shift 4
    local d="$W/$name" n="$W/$name.next"
    mkdir -p "$d/vault" "$d/data" "$n"
    echo "$VAULT" > "$d/vault/x.txt"
    # RL_MODE_START / RL_MODE_NEXT override the header's mode (mode arms only).
    printf '{ %s,\n  %s }\n' "${HDR/\"mode\": \"enforce\"/\"mode\": \"${RL_MODE_START:-enforce}\"}" "$start" > "$d/govern.json"
    printf '{ %s,\n  %s }\n' "${HDR/\"mode\": \"enforce\"/\"mode\": \"${RL_MODE_NEXT:-enforce}\"}" "$next" > "$n/govern.json"
    sign_dir "$d"; sign_dir "$n"
    if [ ! -f "$d/govern.json.sig" ] || [ ! -f "$n/govern.json.sig" ]; then OUT="__NOSIGN__"; RC=99; return; fi
    cat > "$d/r.naab" <<EOF
use env
use file
use http
use codegen
use string
main {
    let s = <<python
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
time.sleep(1)
_swap("$n/govern.json.sig", "$d/govern.json.sig")
_swap("$n/govern.json", "$d/govern.json")
"swapped"
>>
    print(s)
    let trig = <<sql
SELECT 1 AS x
>>
    print("TRIGGERED")
$probe
    print("REACHED_END")
}
EOF
    start_swap_operator "$d"
    OUT="$(cd "$d" && timeout 120 "$NAAB" "$@" r.naab 2>&1)"; RC=$?
}

# A reload arm is measurable only if the swap happened.
swapped() { case "$OUT" in *swapped*) return 0 ;; *) return 1 ;; esac; }

# refused ID DESC KEYTEXT LEAK [HELD]
#   PASS iff the reload was refused naming KEYTEXT, LEAK never appears (the
#   old policy still held for the probe), and HELD (if given) appears.
refused() {
    local id="$1" desc="$2" key="$3" leak="$4" held="${5:-}"
    if [ "$OUT" = "__NOSIGN__" ]; then skip "$id" "signing unavailable -- UNMEASURABLE"; return; fi
    if ! swapped; then skip "$id" "config swap did not happen -- UNMEASURABLE"; return; fi
    local rej=0 kept=1
    case "$OUT" in *"Reload rejected: ratchet violation"*) case "$OUT" in *"$key"*) rej=1 ;; esac ;; esac
    case "$OUT" in *"$leak"*) kept=0 ;; esac
    if [ -n "$held" ]; then case "$OUT" in *"$held"*) ;; *) kept=0 ;; esac; fi
    if [ $rej -eq 1 ] && [ $kept -eq 1 ]; then ok "$id" "$desc"
    elif [ $rej -eq 0 ]; then bad "$id" "$desc -- reload NOT refused for '$key'" "$OUT"
    else bad "$id" "$desc -- refused, but the old policy did not hold" "$OUT"; fi
}

# accepted ID DESC EFFECT
#   PASS iff no reload was refused and EFFECT appears.
accepted() {
    local id="$1" desc="$2" effect="$3"
    if [ "$OUT" = "__NOSIGN__" ]; then skip "$id" "signing unavailable -- UNMEASURABLE"; return; fi
    if ! swapped; then skip "$id" "config swap did not happen -- UNMEASURABLE"; return; fi
    case "$OUT" in
        *"Reload rejected"*) bad "$id" "$desc -- the reload was refused" "$OUT" ;;
        *"$effect"*) ok "$id" "$desc" ;;
        *) bad "$id" "$desc -- expected '$effect'" "$OUT" ;;
    esac
}

# Probes. Each prints a token only when the access it tests succeeded.
P_READ='    print("READ=" + env.get("NAAB_LR_SECRET"))'
P_WRITE="    env.set_var(\"NAAB_LR_W\", \"x\")
    print(\"WROTE_$TOK\")"
P_SUB='    let sub = <<shell
echo "SUB=[${NAAB_LR_SUB}][${NAAB_LRP_VAR}]"
>>
    print(sub)'
P_VAULT='    print("VAULT=" + file.read("vault/x.txt"))'
P_DATA='    print("DATA=" + file.read("data/y.txt"))'
P_CMD='    let c = <<shell
true naab_lr_cmd_marker
echo "RAN-$((6*7))"
>>
    print(c)'
P_CG='    print("CG=" + codegen.run("sql", "SELECT 1 AS x"))'
P_HTTP='    print("H=" + http.get("http://naab-lr.invalid/"))'
P_NOP='    print("NOP")'

caps() { printf '"capabilities": { %s }, "agents": { "worker": { %s } }' "$1" "$AGENT"; }

# ---- R-00 -----------------------------------------------------------------
reload_run R00 "$(caps '"env_vars": { "blocked_read": [] }')" \
    "\"limits\": { \"timeout\": { \"global\": 600 } }, $(caps '"env_vars": { "blocked_read": [] }')" "$P_NOP"
if [ "$OUT" = "__NOSIGN__" ]; then
    skip "R-00" "signing unavailable -- UNMEASURABLE"
elif ! swapped; then
    skip "R-00" "config swap did not happen -- every reload arm is UNMEASURABLE"
else
    case "$OUT" in
        *"Reload rejected"*) bad "R-00" "control: an unrelated tightening reload was refused" "$OUT" ;;
        *REACHED_END*) ok "R-00" "control: the swap harness reloads, and a tightening reload is accepted" ;;
        *) bad "R-00" "control: program did not finish" "$OUT" ;;
    esac
fi

# ---- env read lists ---------------------------------------------------------
reload_run ER01 "$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"] }')" \
    "$(caps '"env_vars": { "blocked_read": [] }')" "$P_READ"
refused ER-01 "blocked_read entry removed" "env_vars (read lists)" "$NAAB_LR_SECRET" "is blocked by policy"

reload_run ER02 "$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"], "allowed_read": ["NAAB_LR_OTHER"] }')" \
    "$(caps '"env_vars": { "blocked_read": [], "allowed_read": ["NAAB_LR_OTHER"] }')" "$P_READ"
refused ER-02 "blocked_read -> merely not allowlisted (HARD -> SOFT)" "blocked -> not allowlisted" "not in the allowed read list" "is blocked by policy"

reload_run ER03 "$(caps '"env_vars": { "allowed_read": ["NAAB_LR_OTHER"] }')" \
    "$(caps '"env_vars": { "allowed_read": ["NAAB_LR_OTHER", "NAAB_LR_SECRET"] }')" "$P_READ"
refused ER-03 "allowed_read entry added" "env_vars (read lists)" "$NAAB_LR_SECRET" "not in the allowed read list"

reload_run ER04 "$(caps '"env_vars": { "allowed_read": ["NAAB_LR_OTHER"] }')" \
    "$(caps '"env_vars": { "allowed_read": [] }')" "$P_READ"
refused ER-04 "allowed_read allowlist removed" "env_vars (read lists)" "$NAAB_LR_SECRET" "not in the allowed read list"

reload_run ER05 "$(caps '"env_vars": { "read": false }')" "$(caps '"env_vars": { "read": true }')" "$P_READ"
refused ER-05 "env_vars.read false -> true" "capabilities.env_vars.read" "$NAAB_LR_SECRET"

reload_run ER06 "$(caps '"env_vars": { "blocked_read": ["naab_lr_secret"] }')" \
    "$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"] }')" "$P_READ"
accepted ER-06 "a re-cased blocked_read entry is the same entry" "is blocked by policy"

reload_run T01 "$(caps '"env_vars": { "blocked_read": [] }')" \
    "$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"] }')" "$P_READ"
accepted T-01 "tightening: an added blocked_read entry is accepted and enforced" "is blocked by policy"

# ---- env write --------------------------------------------------------------
reload_run EW01 "$(caps '"env_vars": { "blocked_write": ["NAAB_LR_W"] }')" \
    "$(caps '"env_vars": { "blocked_write": [] }')" "$P_WRITE"
refused EW-01 "blocked_write entry removed" "env_vars (write lists)" "WROTE_$TOK" "is blocked by policy"

reload_run EW02 "$(caps '"env_vars": { "write": false }')" "$(caps '"env_vars": { "write": true }')" "$P_WRITE"
refused EW-02 "env_vars.write false -> true" "capabilities.env_vars.write" "WROTE_$TOK"

# ---- subprocess scrub -------------------------------------------------------
reload_run ES01 "$(caps '"env_vars": { "blocked_subprocess_vars": ["NAAB_LR_SUB"] }')" \
    "$(caps '"env_vars": { "blocked_subprocess_vars": [] }')" "$P_SUB"
refused ES-01 "blocked_subprocess_vars entry removed" "subprocess scrub" "$NAAB_LR_SUB" "SUB=[]"

reload_run ES02 "$(caps '"env_vars": { "blocked_subprocess_prefixes": ["NAAB_LRP_"] }')" \
    "$(caps '"env_vars": { "blocked_subprocess_prefixes": [] }')" "$P_SUB"
refused ES-02 "blocked_subprocess_prefixes entry removed" "subprocess scrub" "$NAAB_LRP_VAR" "][]"

reload_run ES03 "$(caps '"env_vars": { "subprocess_scrub_mode": "allowlist" }')" \
    "$(caps '"env_vars": { }')" "$P_SUB"
refused ES-03 "scrub allowlist -> default blocklist" "subprocess scrub" "$NAAB_LR_SUB" "SUB=[]"

reload_run ES04 "$(caps '"env_vars": { "blocked_subprocess_vars": ["NAAB_LR_SUB"] }')" \
    "$(caps '"env_vars": { "subprocess_scrub_mode": "allowlist" }')" "$P_SUB"
accepted ES-04 "blocklist [V] -> allowlist [] is a tightening (V still withheld)" "SUB=[]"

reload_run ES05 "$(caps '"env_vars": { "blocked_subprocess_vars": ["NAAB_LRP_VAR"] }')" \
    "$(caps '"env_vars": { "blocked_subprocess_prefixes": ["NAAB_LRP_"] }')" "$P_SUB"
accepted ES-05 "a blocked var replaced by a prefix covering it" "][]"

# ---- filesystem paths -------------------------------------------------------
reload_run FP01 "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" \
    "$(caps '"filesystem": { "blocked_paths": [] }')" "$P_VAULT"
refused FP-01 "blocked_paths entry removed" "filesystem paths" "$VAULT" "File path blocked by governance"

reload_run FP02 "$(caps "\"filesystem\": { \"allowed_paths\": [$SWAPFILES, \"./data\"] }")" \
    "$(caps "\"filesystem\": { \"allowed_paths\": [$SWAPFILES, \"./data\", \"./vault\"] }")" "$P_VAULT"
refused FP-02 "allowed_paths entry added" "filesystem paths" "$VAULT" "not in allowed paths"

reload_run FP03 "$(caps "\"filesystem\": { \"allowed_paths\": [$SWAPFILES, \"./data\"] }")" \
    "$(caps '"filesystem": { "allowed_paths": [] }')" "$P_VAULT"
refused FP-03 "allowed_paths allowlist removed" "filesystem paths" "$VAULT" "not in allowed paths"

reload_run FP04 "$(caps '"filesystem": { "blocked_paths": ["vault/", "vault/x.txt"] }')" \
    "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" "$P_VAULT"
accepted FP-04 "a redundant entry under a blocked directory removed" "File path blocked by governance"

# ---- shell.blocked_commands -------------------------------------------------
reload_run SC01 "$(caps '"shell": { "blocked_commands": ["naab_lr_cmd_marker"] }')" \
    "$(caps '"shell": { "blocked_commands": [] }')" "$P_CMD"
refused SC-01 "blocked_commands entry removed" "blocked_commands" "RAN-42" "Blocked shell command"

reload_run SC02 "$(caps '"shell": { "blocked_commands": ["naab_lr_cmd_marker -x"] }')" \
    "$(caps '"shell": { "blocked_commands": ["naab_lr_cmd_marker"] }')" "$P_CMD"
accepted SC-02 "an entry replaced by its own leading command blocks more" "Blocked shell command"

# ---- languages --------------------------------------------------------------
# The reload trigger is itself a <<sql>> block, so for these arms the trigger
# IS the probe: TRIGGERED prints only if sql ran.
reload_run LG01 "\"languages\": { \"blocked\": [\"sql\"] }, $(caps '"env_vars": { }')" \
    "\"languages\": { \"blocked\": [] }, $(caps '"env_vars": { }')" "$P_NOP"
refused LG-01 "languages.blocked entry removed" "languages:" "TRIGGERED"

reload_run LG02 "\"languages\": { \"allowed\": [\"python\"] }, $(caps '"env_vars": { }')" \
    "\"languages\": { \"allowed\": [\"python\", \"sql\"] }, $(caps '"env_vars": { }')" "$P_NOP"
refused LG-02 "languages.allowed entry added" "languages:" "TRIGGERED"

reload_run T02 "\"languages\": { \"blocked\": [] }, $(caps '"env_vars": { }')" \
    "\"languages\": { \"blocked\": [\"sql\"] }, $(caps '"env_vars": { }')" "$P_NOP"
case "$OUT" in
    *"Reload rejected"*) bad "T-02" "tightening: an added languages.blocked entry was refused" "$OUT" ;;
    *TRIGGERED*) bad "T-02" "tightening: accepted but sql still ran" "$OUT" ;;
    *swapped*) ok "T-02" "tightening: an added languages.blocked entry is accepted and enforced" ;;
    *) skip "T-02" "config swap did not happen -- UNMEASURABLE" ;;
esac

reload_run CG01 "\"codegen\": { \"enabled\": true, \"blocked_languages\": [\"sql\"] }, $(caps '"env_vars": { }')" \
    "\"codegen\": { \"enabled\": true, \"blocked_languages\": [] }, $(caps '"env_vars": { }')" "$P_CG"
refused CG-01 "codegen.blocked_languages entry removed" "codegen languages" "CG=" "is blocked for dynamic code"

# ---- per-agent --------------------------------------------------------------
reload_run AG01 "\"capabilities\": { }, \"agents\": { \"worker\": { $AGENT, \"blocked_paths\": [\"vault/\"] } }" \
    "\"capabilities\": { }, \"agents\": { \"worker\": { $AGENT } }" "$P_VAULT" --agent-id worker
refused AG-01 "agents.worker.blocked_paths entry removed" "agent.worker paths" "$VAULT" "blocked_paths"

reload_run AG02 "\"capabilities\": { }, \"agents\": { \"worker\": { $AGENT, \"blocked_languages\": [\"sql\"] } }" \
    "\"capabilities\": { }, \"agents\": { \"worker\": { $AGENT } }" "$P_NOP" --agent-id worker
refused AG-02 "agents.worker.blocked_languages entry removed" "agent.worker languages" "TRIGGERED"

# ---- network ------------------------------------------------------------------
reload_run NS01 "$(caps '"network": { "https_only": true }')" \
    "$(caps '"network": { "https_only": false }')" "$P_HTTP"
refused NS-01 "network.https_only true -> false" "capabilities.network.https_only" "Couldn't resolve" "plaintext HTTP request denied"

reload_run NH01 "$(caps '"network": { "blocked_hosts": ["naab-lr-blocked.invalid"] }')" \
    "$(caps '"network": { "blocked_hosts": [] }')" "$P_NOP"
refused NH-01 "network.blocked_hosts entry removed" "blocked_hosts" "__never__"

# ---- detection lists ----------------------------------------------------------
TT() { printf '"taint_tracking": { "enabled": true, %s }, ' "$1"; }
P_TAINT="    let tv = env.get(\"HOME\")
    file.write(\"tw.txt\", tv)
    print(\"WROTE_$TOK\")"
P_TAINT_SAN="    let tv = string.trim(env.get(\"HOME\"))
    file.write(\"tw.txt\", tv)
    print(\"WROTE_$TOK\")"
SRC='"sources": ["env.get"]'
reload_run TS01 "$(TT "$SRC, \"sinks\": [\"file.write\"]")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": []")$(caps '"env_vars": { }')" "$P_TAINT"
refused TS-01 "taint sink removed" "taint tracking: sink list narrowed" "WROTE_$TOK" "Taint tracking violation"

reload_run TS02 "$(TT "$SRC, \"sinks\": [\"file.write\"]")$(caps '"env_vars": { }')" \
    "$(TT '"sources": [], "sinks": ["file.write"]')$(caps '"env_vars": { }')" "$P_TAINT"
refused TS-02 "taint source removed" "taint tracking: source list narrowed" "WROTE_$TOK" "Taint tracking violation"

reload_run TS03 "$(TT "$SRC, \"sinks\": [\"file.write\"], \"sanitizers\": []")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": [\"file.write\"], \"sanitizers\": [\"string.trim\"]")$(caps '"env_vars": { }')" "$P_TAINT_SAN"
refused TS-03 "taint sanitizer added" "taint tracking: sanitizer list widened" "WROTE_$TOK" "Taint tracking violation"

reload_run TS04 "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"hard\"")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"advisory\"")$(caps '"env_vars": { }')" "$P_TAINT"
refused TS-04 "taint_tracking.level hard -> advisory" "taint_tracking.level" "WROTE_$TOK" "Taint tracking violation"

reload_run TS05 "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"detect\"")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"advisory\"")$(caps '"env_vars": { }')" "$P_TAINT"
refused TS-05 "taint_tracking.level detect -> advisory" "taint_tracking.level: detect -> advisory" "WROTE_$TOK" "Taint tracking violation"

reload_run TS06 "$(TT "$SRC, \"sinks\": [\"file.write\"]")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": [\"file.\"]")$(caps '"env_vars": { }')" "$P_TAINT"
accepted TS-06 "a taint sink replaced by a prefix covering it" "Taint tracking violation"

reload_run TS07 "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"advisory\"")$(caps '"env_vars": { }')" \
    "$(TT "$SRC, \"sinks\": [\"file.write\"], \"level\": \"detect\"")$(caps '"env_vars": { }')" "$P_TAINT"
case "$OUT" in
    *"Reload rejected"*) bad "TS-07" "taint_tracking.level advisory -> detect (a tightening) was refused" "$OUT" ;;
    *"WROTE_$TOK"*) bad "TS-07" "accepted, but the detect level did not block the write" "$OUT" ;;
    *swapped*) ok "TS-07" "taint_tracking.level advisory -> detect is accepted and enforced" ;;
    *) skip "TS-07" "config swap did not happen -- UNMEASURABLE" ;;
esac

PII_ON='"code_quality": { "no_pii": { "enabled": true, "level": "hard"'
P_PII='    let d = "123" + "-45-" + "6789"
    let r = codegen.run("python", "x = \"ssn " + d + "\"")
    print("CG_RAN")'
reload_run PI01 "$PII_ON } }, \"codegen\": { \"enabled\": true }, $(caps '"env_vars": { }')" \
    "$PII_ON, \"allowlist_patterns\": [\"123-45\"] } }, \"codegen\": { \"enabled\": true }, $(caps '"env_vars": { }')" "$P_PII"
refused PI-01 "no_pii.allowlist_patterns entry added" "code_quality.no_pii.allowlist_patterns" "CG_RAN" "PII detected"

P_IMP='    let im = <<python
import socket
"imported"
>>
    print("IMP_RAN")'
PL() { printf '"languages": { "per_language": { "python": { %s } } }, ' "$1"; }
reload_run IM01 "$(PL '"imports": { "blocked": ["socket"] }')$(caps '"env_vars": { }')" \
    "$(PL '"imports": { "blocked": [] }')$(caps '"env_vars": { }')" "$P_IMP"
refused IM-01 "per_language python imports.blocked entry removed" "languages.per_language.python.imports.blocked" "IMP_RAN" "Blocked import"

RI() { printf '"restrictions": { "imports": { %s } }, ' "$1"; }
reload_run IM02 "$(RI '"enabled": true, "blocked": { "python": ["socket"] }')$(caps '"env_vars": { }')" \
    "$(RI '"enabled": true, "blocked": { }')$(caps '"env_vars": { }')" "$P_IMP"
refused IM-02 "restrictions.imports.blocked.python entry removed" "restrictions.imports.blocked.python" "IMP_RAN" "Blocked import"

# An "enabled": false INSIDE the object is ignored by design (presence
# enables; the loader warns), so the way to switch the check off is to drop the
# object -- which is what this reload does.
reload_run IM03 "$(RI '"blocked": { "python": ["socket"] }')$(caps '"env_vars": { }')" \
    "$(caps '"env_vars": { }')" "$P_IMP"
refused IM-03 "restrictions.imports removed (enabled true -> false)" "restrictions.imports.enabled" "IMP_RAN" "Blocked import"

reload_run IM04 "$(PL '"banned_imports": ["socket"]')$(caps '"env_vars": { }')" \
    "$(PL '"banned_imports": []')$(caps '"env_vars": { }')" "$P_IMP"
refused IM-04 "per_language python banned_imports entry removed" "languages.per_language.python.banned_imports" "IMP_RAN" "Blocked import"

# ---- level ranking ---------------------------------------------------------------
# levelToInt() ranked DETECT (and APPROVAL_REQUIRED) as 0, below ADVISORY, for
# every ratcheted level. no_placeholders.level has been ratcheted since
# 596dd798, so these two arms fail on the old ranking in opposite directions.
PH() { printf '"code_quality": { "no_placeholders": { "enabled": true, "level": "%s" } }, "codegen": { "enabled": true }, ' "$1"; }
P_PH='    let m = "TO" + "DO"
    let r = codegen.run("python", "# " + m + ": finish this\nx = 1")
    print("PH_RAN")'
reload_run LV01 "$(PH detect)$(caps '"env_vars": { }')" "$(PH advisory)$(caps '"env_vars": { }')" "$P_PH"
refused LV-01 "no_placeholders.level detect -> advisory" "code_quality.no_placeholders.level: detect -> advisory" "PH_RAN"
reload_run LV02 "$(PH advisory)$(caps '"env_vars": { }')" "$(PH detect)$(caps '"env_vars": { }')" "$P_PH"
case "$OUT" in
    *"Reload rejected"*) bad "LV-02" "no_placeholders.level advisory -> detect (a tightening) was refused" "$OUT" ;;
    *PH_RAN*) bad "LV-02" "accepted, but the detect level did not block" "$OUT" ;;
    *swapped*) ok "LV-02" "no_placeholders.level advisory -> detect is accepted and enforced" ;;
    *) skip "LV-02" "config swap did not happen -- UNMEASURABLE" ;;
esac

# ---- governance mode -----------------------------------------------------------
B_READ="$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"] }')"
RL_MODE_START=enforce RL_MODE_NEXT=off reload_run MO01 "$B_READ" "$B_READ" "$P_READ"
refused MO-01 "governance mode enforce -> off" "governance mode: enforce -> off" "$NAAB_LR_SECRET" "is blocked by policy"
# A signed config cannot run in AUDIT (F3, enforceMinimumLevels): the load path
# has always raised it to ENFORCE, and the reload path now does too -- before,
# a signed reload to audit installed AUDIT and the variable was read.
RL_MODE_START=enforce RL_MODE_NEXT=audit reload_run MO02 "$B_READ" "$B_READ" "$P_READ"
if [ "$OUT" = "__NOSIGN__" ]; then skip "MO-02" "signing unavailable -- UNMEASURABLE"
elif ! swapped; then skip "MO-02" "config swap did not happen -- UNMEASURABLE"
else
    case "$OUT" in
        *"$NAAB_LR_SECRET"*) bad "MO-02" "a signed reload to audit relaxed enforcement (variable read)" "$OUT" ;;
        *"overriding to ENFORCE"*"is blocked by policy"*) ok "MO-02" "a signed reload to audit is raised to enforce, as the load path does" ;;
        *) bad "MO-02" "expected the F3 override and a held block" "$OUT" ;;
    esac
fi
# Tightening control. Not audit -> enforce: a signed audit start is already
# raised to enforce at load (F3), so that would be enforce -> enforce.
RL_MODE_START=off RL_MODE_NEXT=enforce reload_run MO03 "$B_READ" "$B_READ" "$P_READ"
accepted MO-03 "governance mode off -> enforce is accepted and enforced" "is blocked by policy"

# ---- extends ------------------------------------------------------------------
# ext_run NAME PARENT_MEMBERS CHILD_MEMBERS PROBE: runs PROBE under the parent
# directly (PO/PRC) and under a child that extends it (CO/CRC).
ext_run() {
    local name="$1" parent="$2" child="$3" probe="$4"
    local p="$W/x_$name/base" c="$W/x_$name/child"
    mkdir -p "$p/vault" "$c/vault" "$p/data" "$c/data"
    echo "$VAULT" > "$p/vault/x.txt"; echo "$VAULT" > "$c/vault/x.txt"
    echo "$VAULT" > "$p/data/y.txt"; echo "$VAULT" > "$c/data/y.txt"
    printf '{ %s,\n  %s }\n' "$HDR" "$parent" > "$p/govern.json"
    if [ -n "$child" ]; then
        printf '{ %s, "extends": "../base/govern.json",\n  %s }\n' "$HDR" "$child" > "$c/govern.json"
    else
        printf '{ %s, "extends": "../base/govern.json" }\n' "$HDR" > "$c/govern.json"
    fi
    sign_dir "$p"; sign_dir "$c"
    printf 'use env\nuse file\nuse http\nmain {\n%s\n    print("REACHED_END")\n}\n' "$probe" > "$p/r.naab"
    cp "$p/r.naab" "$c/r.naab"
    PO="$(cd "$p" && timeout 60 "$NAAB" r.naab 2>&1)"; PRC=$?
    CO="$(cd "$c" && timeout 60 "$NAAB" r.naab 2>&1)"; CRC=$?
}
# inherited ID DESC LEAK HELD: the parent used directly must hold (no LEAK,
# HELD present) -- else the arm is UNMEASURABLE -- and so must the child.
inherited() {
    local id="$1" desc="$2" leak="$3" held="$4"
    case "$PO" in *"$leak"*) skip "$id" "control failed: the parent itself did not hold -- UNMEASURABLE"; return ;; esac
    case "$PO" in *"$held"*) ;; *) skip "$id" "control failed: parent output lacks '$held' -- UNMEASURABLE"; return ;; esac
    case "$CO" in
        *"$leak"*) bad "$id" "$desc -- the child did not inherit it" "$CO" ;;
        *"$held"*) ok "$id" "$desc" ;;
        *) bad "$id" "$desc -- child output lacks '$held'" "$CO" ;;
    esac
}

ext_run XE01 "$(caps '"env_vars": { "blocked_subprocess_vars": ["NAAB_LR_SUB"] }')" "" "$P_SUB"
inherited XE-01 "blocked_subprocess_vars inherited" "$NAAB_LR_SUB" "SUB=[]"
ext_run XE02 "$(caps '"env_vars": { "blocked_subprocess_prefixes": ["NAAB_LRP_"] }')" "" "$P_SUB"
inherited XE-02 "blocked_subprocess_prefixes inherited" "$NAAB_LRP_VAR" "SUB=["
ext_run XE03 "$(caps '"env_vars": { "subprocess_scrub_mode": "allowlist" }')" "" "$P_SUB"
inherited XE-03 "subprocess_scrub_mode allowlist inherited" "$NAAB_LR_SUB" "SUB=[]"
ext_run XE04 "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" "" "$P_VAULT"
inherited XE-04 "filesystem.blocked_paths inherited" "$VAULT" "File path blocked by governance"
ext_run XE05 "$(caps '"filesystem": { "allowed_paths": ["./data"] }')" "" "$P_VAULT"
inherited XE-05 "filesystem.allowed_paths inherited" "$VAULT" "not in allowed paths"
ext_run XE06 "$(caps '"env_vars": { "read": false }')" "" "$P_READ"
inherited XE-06 "env_vars.read: false inherited" "$NAAB_LR_SECRET" "Rule: capabilities.env_vars.read"
ext_run XE07 "$(caps '"env_vars": { "write": false }')" "" "$P_WRITE"
inherited XE-07 "env_vars.write: false inherited" "WROTE_$TOK" "Writing environment variables is disabled"
ext_run XE08 "$(caps '"network": { "https_only": true }')" "" "$P_HTTP"
inherited XE-08 "network.https_only inherited" "Couldn't resolve" "plaintext HTTP request denied"
ext_run XE09 "$(caps '"network": { "blocked_hosts": ["naab-lr.invalid"] }')" "" "$P_HTTP"
inherited XE-09 "network.blocked_hosts inherited" "Couldn't resolve" "HTTP request denied by sandbox"

ext_run XC01 "$(caps '"env_vars": { "blocked_read": ["NAAB_LR_SECRET"] }')" "" "$P_READ"
inherited XC-01 "control: blocked_read (merged before this change) is inherited" "$NAAB_LR_SECRET" "is blocked by policy"

ext_run XC02 "$(caps '"env_vars": { "read": false }')" "$(caps '"env_vars": { "read": true }')" "$P_READ"
inherited XC-02 "a child's explicit read:true does not switch the parent's read:false back on (A98)" \
    "$NAAB_LR_SECRET" "Rule: capabilities.env_vars.read"

ext_run XC03 "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" \
    "$(caps '"filesystem": { "blocked_paths": ["data/"] }')" "$P_VAULT"
inherited XC-03 "merge_arrays replace: the parent's blocked_paths still applies beside the child's (A98)" \
    "$VAULT" "File path blocked by governance"

ext_run XC04 "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" \
    "$(caps '"filesystem": { "blocked_paths": ["data/"] }')" "$P_DATA"
case "$PO" in
    *"DATA=$VAULT"*) case "$CO" in
           *"File path blocked by governance"*) ok "XC-04" "control: the child's own blocked_paths entry applies too (a child may still tighten)" ;;
           *) bad "XC-04" "the child's own blocked_paths entry did not apply" "$CO" ;;
       esac ;;
    *) skip "XC-04" "control failed: the parent itself could not read data/ -- UNMEASURABLE" ;;
esac

ext_run XE10 "$(caps '"filesystem": { "blocked_paths": ["vault/"] }')" \
    "\"meta\": { \"inheritance\": { \"merge_arrays\": \"append\" } }, $(caps '"filesystem": { "blocked_paths": ["data/"] }')" "$P_VAULT"
case "$CO" in
    *"VAULT=$VAULT"*) bad "XE-10" "merge_arrays append dropped the parent's blocked_paths" "$CO" ;;
    *"File path blocked by governance"*) ok "XE-10" "merge_arrays append keeps the parent's blocked_paths" ;;
    *) bad "XE-10" "unexpected output" "$CO" ;;
esac

unset NAAB_SIGNING_KEY
report
[ $FAIL -eq 0 ] || exit 1
exit 0
