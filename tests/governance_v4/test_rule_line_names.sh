#!/usr/bin/env bash
# ============================================================
# test_rule_line_names.sh -- a refusal's "Rule:" line names the rule (A288)
#
# THE DEFECT
#
# formatError() prints its rule argument as the message's "  Rule: " line, and
# naab-lsp reads that line back as the diagnostic's code. Seven protected-file
# refusals in checkPathAccessImpl() passed a sentence there instead of a name
# ("Rule: the engine records this run's governance evidence in this file"),
# copied from one site to the next since the guidance-source refusal; five more
# passed a sentence that starts with a key ("capabilities.filesystem.
# allowed_paths does not match", "...blocked_paths contains \"vault\"",
# "manifest modules", "manifest agents"). Observed on master e7603a44: a write
# over the telemetry file printed the sentence on the Rule line.
#
# THE FIX
#
# Each passes a rule name -- the one it is enforced under, or for the path
# lists the setting that refused (capabilities.filesystem.allowed_paths /
# blocked_paths, which a reader and test_reload_startup_overlays.sh RL-04 use
# to tell the two apart) -- and the sentence moves into the help text, so
# nothing the message said is lost. tools/rule_line_check.py reads every formatError()
# call and fails on a rule literal that is not a name.
#
#   RL-00   tools/rule_line_check.py finds no formatError() rule literal that is
#           a sentence (12 on master)
#   RL-00c  CONTROL: the checker flags a planted sentence and passes a name, a
#           `name = value` and a `name["entry"]` form -- it can fail
#   RL-01..RL-07  each protected-file refusal (guidance source, plugin, project
#           context file, evidence file, state file, governance cache,
#           process environment file) exits 3, leaves the file unchanged, prints
#           its rule name on the Rule line and keeps its explanation in the help
#   RL-08   a path outside allowed_paths: Rule names
#           capabilities.filesystem.allowed_paths
#   RL-09   a path under blocked_paths: Rule names
#           capabilities.filesystem.blocked_paths, and the matched entry is still
#           named in the message
#   RL-C    CONTROL: the env-var refusal's Rule line, a name on master too --
#           the probe reads Rule lines at all
#
# Kill table (run by hand; observed 2026-12-12, all five killed -- K5 by running
# the mutated checker on RL-00c's planted file):
#   K1  the evidence refusal's rule argument back to the sentence  -> RL-00, RL-04
#   K2  the blocked_paths rule argument back to "... contains"     -> RL-00, RL-09
#   K3  the state-file help without the moved sentence             -> RL-05
#   K4  the manifest rule argument back to "manifest modules"      -> RL-00
#   K5  rule_line_check.py's NAME accepting any text               -> RL-00c
#
# Needs Linux for RL-07 (/proc/self/environ); elsewhere that arm is
# UNMEASURABLE.
# ============================================================

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$ROOT/build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
PY="$(command -v python3 || command -v python)"

echo "=== A refusal's Rule line names the rule (A288) ==="
if [ ! -x "$NAAB" ]; then echo "  SKIP naab-lang not built -- UNMEASURABLE"; exit 1; fi

source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store                 # unsigned configs; no key installed here
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_ruleline_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] $2 -- UNMEASURABLE"; }

# --- RL-00 / RL-00c: the source scan ----------------------------------------
SCAN=$(cd "$ROOT" && "$PY" tools/rule_line_check.py 2>&1); SRC=$?
if [ "$SRC" -eq 0 ] && grep -q 'not a rule name: 0$' <<<"$SCAN"; then
    pass RL-00 "no formatError() rule literal is a sentence ($(tail -1 <<<"$SCAN"))"
else fail RL-00 "rule literals that are not names (rc=$SRC)" "$SCAN"; fi

P="$W/planted.cpp"
cat > "$P" <<'EOF'
void a() { formatError(L, "w", "", "a.b.c", "h", "", ""); }
void b() { formatError(L, "w", "", "a.b = " + v, "h", "", ""); }
void c() { formatError(L, "w", "", "custom_rules[\"" + id + "\"]", "h", "", ""); }
void d() { formatError(L, "w", "", "the engine reads this file back", "h", "", ""); }
EOF
PS=$("$PY" "$ROOT/tools/rule_line_check.py" "$P" 2>&1); PRC=$?
if [ "$PRC" -eq 1 ] && grep -q 'planted.cpp:4: the engine reads' <<<"$PS" \
   && grep -q 'rule literals judged: 4, not a rule name: 1$' <<<"$PS"; then
    pass RL-00c "CONTROL: the checker flags the planted sentence and only it"
else fail RL-00c "expected exactly line 4 flagged (rc=$PRC)" "$PS"; fi

# --- the runtime arms ---------------------------------------------------------
# proj ID CONFIG-JSON PROGRAM -> D
proj() {
    D="$W/$1"; mkdir -p "$D"
    printf '%s\n' "$2" > "$D/govern.json"
    printf '%s\n' "$3" > "$D/t.naab"
}
run() { RC=0; OUT=$(cd "$D" && timeout 120s "$NAAB" run t.naab 2>&1) || RC=$?; }
# The Rule line of the refusal: the first one after its "Governance error:"
# header (an advisory printed before it, CONTRA-013's, has its own).
rule_line() { awk '/Governance error: /{e=1} e && /^  Rule: /{sub(/^  Rule: /,""); sub(/\r$/,""); print; exit}' <<<"$OUT"; }
sum() { cksum < "$1" 2>/dev/null; }

# check ID FILE EXPECTED-RULE EXPLANATION-REGEX DESCRIPTION
# FILE (relative to D) must be unchanged; empty FILE skips that half.
check() {
    local id="$1" f="$2" want="$3" expl="$4" what="$5" before="" after="" got
    [ -n "$f" ] && before=$(sum "$D/$f")
    run
    [ -n "$f" ] && after=$(sum "$D/$f")
    got=$(rule_line)
    if [ "$RC" -eq 3 ] && [ "$got" = "$want" ] && [ "$before" = "$after" ] \
       && grep -qiE "$expl" <<<"$OUT"; then
        pass "$id" "$what: Rule: $got"
    else
        fail "$id" "$what: expected exit 3, Rule: $want, the file unchanged and the explanation kept (rc=$RC, Rule: $got)" "$OUT"
    fi
}

BASE='"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "write"}}'

# RL-01 guidance source
proj RL-01 "{$BASE, \"guidance\": {\"sources\": [\"guide.md\"]}}" 'main { file.write("guide.md", "x") }'
printf '# Guide\n\nUse the data directory.\n' > "$D/guide.md"
check RL-01 guide.md guidance.sources "reads or runs this file to give its agents guidance" "a guidance source"

# RL-02 governance plugin
proj RL-02 "{$BASE, \"governance_plugins\": [{\"file\": \"plugin.naab\", \"rules\": [{\"id\": \"RL-PLUG\", \"function\": \"check_ok\", \"description\": \"probe\", \"level\": \"advisory\", \"trigger\": \"polyglot_block\", \"languages\": [\"javascript\"], \"message\": \"probe\", \"help\": \"probe\"}]}]}" \
    'main { file.write("plugin.naab", "x") }'
printf 'export function check_ok(ctx) {\n    return { "pass": true }\n}\n' > "$D/plugin.naab"
check RL-02 plugin.naab governance.plugin_files "runs this file, or looks for its code here" "a governance plugin"

# RL-03 project context file that wrote a rule
proj RL-03 "{$BASE, \"guidance\": {\"enabled\": false}, \"project_context\": {\"enabled\": true}}" \
    'main { file.write("CLAUDE.md", "x") }'
printf '# Project\n\nNever use eval().\n' > "$D/CLAUDE.md"
check RL-03 CLAUDE.md governance.project_context_files "turned this file.s text into rules" "a project instruction file"

# RL-04 evidence file
proj RL-04 "{$BASE, \"telemetry\": {\"enabled\": true, \"output_file\": \"t.jsonl\"}}" \
    'main { file.write("t.jsonl", "x") }'
check RL-04 "" governance.evidence_files "records this run.s governance evidence in this file" "the telemetry file"

# RL-05 engine state file (the governance baseline)
proj RL-05 "{$BASE, \"governance_baseline\": {\"enabled\": true}}" \
    'main { file.write(".naab/governance-baseline.json", "{}") }'
mkdir -p "$D/.naab"; printf '{"version": 1}\n' > "$D/.naab/governance-baseline.json"
check RL-05 .naab/governance-baseline.json governance.state_files "reads this file back to make its own decisions" "a governance state file"

# RL-06 the governance cache directory
proj RL-06 "{$BASE}" 'main { file.write(".naab_cache/x.json", "{}") }'
mkdir -p "$D/.naab_cache"
check RL-06 "" governance.state_files "keeps the results of earlier reviews here" "the governance cache"
[ -e "$D/.naab_cache/x.json" ] && fail RL-06w "the refused write landed"

# RL-07 the process environment file under an env-read restriction
if [ "$(uname -s)" = "Linux" ] && [ -r /proc/self/environ ]; then
    proj RL-07 '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "write"}, "env_vars": {"blocked_read": ["NAAB_RL_HIDDEN"]}}}' \
        'main { print(file.read("/proc/self/environ")) }'
    RC=0; OUT=$(cd "$D" && NAAB_RL_HIDDEN=rl-secret-value timeout 120s "$NAAB" run t.naab 2>&1) || RC=$?
    got=$(rule_line)
    if [ "$RC" -eq 3 ] && [ "$got" = "capabilities.env_vars" ] && ! grep -q 'rl-secret-value' <<<"$OUT" \
       && grep -qi 'restricts environment reads' <<<"$OUT"; then
        pass RL-07 "the process environment file: Rule: $got"
    else fail RL-07 "expected exit 3, Rule: capabilities.env_vars, no value printed (rc=$RC, Rule: $got)" "$OUT"; fi
else
    skip RL-07 "needs Linux /proc"
fi

# RL-08 a path outside allowed_paths
proj RL-08 '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "write", "allowed_paths": ["./data"]}}}' \
    'main { file.write("other.txt", "x") }'
mkdir -p "$D/data"
check RL-08 "" capabilities.filesystem.allowed_paths "not under any allowed" "a path outside allowed_paths"
[ -e "$D/other.txt" ] && fail RL-08w "the refused write landed"

# RL-09 a path under blocked_paths
proj RL-09 '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"filesystem": {"mode": "write", "blocked_paths": ["vault/"]}}}' \
    'main { file.write("vault/x.txt", "x") }'
mkdir -p "$D/vault"
check RL-09 "" capabilities.filesystem.blocked_paths 'blocked entry.*vault' "a path under blocked_paths"
[ -e "$D/vault/x.txt" ] && fail RL-09w "the refused write landed"

# RL-C CONTROL: a refusal whose Rule line was a name already
proj RL-C '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"env_vars": {"blocked_read": ["NAAB_RL_HIDDEN"]}}}' \
    'main { print(env.get("NAAB_RL_HIDDEN")) }'
run; got=$(rule_line)
if [ "$RC" -eq 3 ] && [ -n "$got" ] && [[ "$got" =~ ^capabilities\.env_vars ]]; then
    pass RL-C "CONTROL: the probe reads a Rule line (Rule: $got)"
else fail RL-C "expected exit 3 and a capabilities.env_vars Rule line (rc=$RC, Rule: $got)" "$OUT"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
