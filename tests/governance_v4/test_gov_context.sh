#!/usr/bin/env bash
# ============================================================
# test_gov_context.sh -- naab-gov context TARGET: what governs a rule, a
# language, an agent role or a file, and why (Bundle 21 PR 4)
#
# Report only: it runs none of the program, fires no hook, writes no
# telemetry. It shows states, levels, where in the extends chain a section is
# set, rationales (through the filter refusals use), what the project's files
# add and whether each took effect, guidance headings and the run history's
# refusals and repairs -- and never a value a check matches or scores against.
#
#   CX-00  no govern.json governs the target: UNMEASURABLE (exit 2)
#   CX-01  a rule: its section, switch, level, the file that sets it, its rationale
#   CX-02  the extends chain: a parent's section is named as set in the parent;
#          set in both, the child is listed first
#   CX-02c CONTROL: the chain itself is listed
#   CX-03  a rule no section governs: UNMEASURABLE (exit 2)
#   CX-04  no value reaches any target's report, text or JSON: banned names,
#          blocked commands, custom rule patterns, key variable names, sanitizer
#          lists, paths, thresholds, golden cases, contract clauses, model names
#   CX-04c CONTROL: the config holds every one of them, and the reports ran
#   CX-05  a language: refused by languages.blocked; per-language settings
#          counted, not listed
#   CX-05c CONTROL: another language reads allowed
#   CX-06  an agent role: its actions and switches
#   CX-07  a file: a blocked path is refused for the program; govern.json is
#          protected; a program's block languages and its contracts' kinds
#   CX-08  project files: a CLAUDE.md ban is listed as having written a rule,
#          without the banned name; a preference is listed with its words
#   CX-09  guidance: a refusal's section is named by heading, its text not shown
#   CX-10  run history: a refusal is listed for its rule and for its file
#   CX-11  writes nothing and fires nothing: the telemetry file is unchanged,
#          a hook's marker is absent
#   CX-11c CONTROL: the same hook fires on a real run of the same project
#   CX-11g CONTROL: the guidance a pull and a refusal select is not empty
#   CX-12  runs none of the program: a file target's main writes nothing
#   CX-13  --json is valid JSON with verdict REPORT
#   CX-14  (Bundle 22 PR 3) no guidance key: a rule lists the instruction-file
#          section its refusal shows, marked defaulted; CX-14c CONTROL: with
#          guidance switched off the same rule reads off
#   CX-20  (A317) each project-file line answers the six questions
#   CX-21  who a line governs: program / coding assistant / AI agents /
#          external workflow / undetermined
#   CX-22  an unprotected file-edit line: a proposal that ADDS to
#          patch_check.protected_paths and keeps the listed entry, and what
#          it weakens as naab-gov diff judged it (its request count equals
#          diff's own: a fixed answer cannot pass); CX-22c CONTROL: a
#          protected path reads protected, no proposal
#   CX-23  writes nothing in the project, leaves no scratch copy
#   CX-24  a ban's line is not shown as what was written
#   CX-25  what a line asks: never / always -> hard, avoid -> advisory,
#          neither -> unspecified
#   CX-26  (A316) a sentence describing code writes no ban; CX-26c CONTROL:
#          the same name in an instruction does
#   CX-27  (A318) a line NAAb did not read gets the closest setting as a hint,
#          labelled not protection (protected stays no), with what the edit
#          would do as naab-gov diff judged it (the counts are diff's own,
#          computed by this suite from the files); CX-27b each shape names
#          its setting; CX-27c CONTROL: no hint for the coding assistant's
#          line, a description, or a forbidding word in another sentence
#   CX-28  the measured effect says LOOSENS when the hinted edit widens an
#          allowlist the project already has
#   CX-29  an edit govern.json already makes reads "changes nothing"
#   CX-30  a hint for a line about part of the project says the setting is
#          project-wide; CONTROL: none on a plain line
#   CX-31  the hints write nothing in the project, leave no scratch copy
#   CX-32  a code span's backticks are shown; CONTROL: an escape byte reads ?
#   CX-33  (A416) no suggestion is a line that govern.json refuses: for a line
#          naming "secrets/*" it is "secrets/", and for "*.env" or "~/.ssh" the
#          advice to name each; CONTROL: each of those lines' own patterns is
#          refused
#   CX-34  (A419) nor for a line naming "$HOME/.ssh" or the variable "$NAME": the
#          advice is to name each, or the variable's bare name (c: a folder "$id")
#   CX-15  (Bundle 22 PR 3) no telemetry: the refusal a run kept in
#          .naab_cache/history.jsonl is listed for its rule; CX-15c CONTROL: a
#          project no run has kept history for reads UNMEASURABLE
#
# KILL TABLE (each mutant applied alone, naab-lang and naab-gov rebuilt, this
# suite run; observed 2026-11-28 on the default build; the arms that turned red):
#   C1  set_in reads only the loaded file, not the chain -> CX-02
#   C2  a ban's directive shown                        -> CX-08
#   C3  per-language lists listed, not counted         -> CX-04 CX-05
#   C5  guidancePull() records its pull                -> CX-11
#   C6  the language verdict ignores languages.blocked -> CX-05
#   C7  the history filter keeps every rule            -> CX-10
#   C8  writesSection() always false                   -> CX-01 CX-02
#   Bundle 22 PR 3 (observed 2026-12-10, same method):
#   C9  a rule's guidance gated on the pull's switch   -> CX-14
#   C10 the private history log never read             -> CX-15
#   C11 defaulted guidance not marked                  -> CX-14
#   C12 weakensOf() returns a fixed "nothing"           -> CX-22
#   C13 the proposal replaces the listed paths          -> CX-22
#   C14 governsOf() always "undetermined"               -> CX-21
#   C15 opensClause() always true (A316)                -> CX-26
#   C16 the scratch copies not removed                  -> CX-23
#   A318 (observed 2026-12-16, same method):
#   C17 hintFor() returns no hint                       -> CX-27 CX-27b CX-28 CX-29 CX-30
#   C18 hintEffectOf() returns a fixed "loosens nothing" -> CX-27 CX-28 CX-29
#   C19 a hint for every subject (no governs gate)      -> CX-27c
#   C20 forbidsNear() reads across sentence ends        -> CX-27c
#   C21 no readsAsInstruction() gate on hints           -> CX-27c
#   C22 the scope note never set                        -> CX-30
#   C23 plain() back to its old character set           -> CX-32
#   C24 the scratch copies of an edit's diff not removed -> CX-23 CX-31
#   (2027-01-01) a pattern suggested as it is written    -> CX-33
#   ... a line whose pattern no name says reads protected -> CX-33
#   ... the rest of a line left out without a word        -> CX-33
#   (A419, 2027-01-01) only "~" is known, not "$HOME"     -> CX-34
#   ... "$id" taken for a variable too                    -> CX-34
#   (C4, the rationale shown unfiltered, is caught by test_rationale_sections.sh
#   RS-03..RS-06, which read it through naab-gov context.)
# ============================================================
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-${1:-$REPO/build/naab-lang}}"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
TEST_TMP="$(mktemp -d)"
trap 'rm -rf "$TEST_TMP"' EXIT
source "$REPO/tests/helpers/trust_setup.sh"; isolate_trust_store

PASS_COUNT=0; FAIL_COUNT=0; SKIP_COUNT=0
pass() { PASS_COUNT=$((PASS_COUNT + 1)); echo "  PASS [$1] $2"; }
fail() { FAIL_COUNT=$((FAIL_COUNT + 1)); echo "  FAIL [$1] $2${3:+ -- $3}"; }

echo "=== naab-gov context (Bundle 21 PR 4) ==="
if [ ! -x "$GOV" ] || [ ! -x "$NAAB" ]; then
    echo "  FAIL [CX-00] naab-gov or naab-lang not built -- UNMEASURABLE, not a pass"
    exit 1
fi

ctx() {  # DIR ARGS... -> out.txt (text), rc
    local d="$1"; shift
    (cd "$d" && "$GOV" context "$@" > ctx.txt 2> ctx_err.txt; echo $? > ctx_rc)
}
ctxj() {  # DIR ARGS... -> ctx.json
    local d="$1"; shift
    (cd "$d" && "$GOV" context "$@" --json > ctx.json 2> ctx_err.txt; echo $? > ctx_rc)
}
jq_py() {  # FILE EXPR -> python expression over j
    python3 -I - "$1" "$2" <<'PY'
import json, sys
try:
    j = json.load(open(sys.argv[1], "rb"))
    print(eval(sys.argv[2], {"j": j}))
except Exception as e:
    print("ERROR", type(e).__name__, e)
PY
}

# ------------------------------------------------------------------
# CX-00 / CX-03
# ------------------------------------------------------------------
d="$TEST_TMP/cx00"; mkdir -p "$d"
ctx "$d" rule:capabilities.network
if [ "$(cat "$d/ctx_rc")" = 2 ] && grep -q "UNMEASURABLE: no govern.json is found" "$d/ctx.txt"; then
    pass "CX-00" "no govern.json governs the target: UNMEASURABLE (exit 2)"
else
    fail "CX-00" "no config did not read UNMEASURABLE" "rc=$(cat "$d/ctx_rc") $(head -c 200 "$d/ctx.txt")"
fi

# ------------------------------------------------------------------
# CX-01 / CX-02 / CX-03
# ------------------------------------------------------------------
d="$TEST_TMP/cx01"; mkdir -p "$d"
cat > "$d/govern.json" <<'EOF'
{"version":"3.0","mode":"enforce",
 "code_quality":{"no_placeholders":{"enabled":true,"level":"hard","rationale":"CX_MARK_PL"}}}
EOF
ctxj "$d" rule:code_quality.no_placeholders
got=$(jq_py "$d/ctx.json" '(j["rules"][0]["section"], j["rules"][0]["enabled"], j["rules"][0]["level"], j["rules"][0]["set_in"], j["rules"][0]["rationale"])')
if [ "$(cat "$d/ctx_rc")" = 0 ] && [ "$got" = "('code_quality.no_placeholders', True, 'hard', ['govern.json'], 'CX_MARK_PL')" ]; then
    pass "CX-01" "a rule: its section, switch, level, the file that sets it and its rationale"
else
    fail "CX-01" "the rule's entry is wrong" "rc=$(cat "$d/ctx_rc") $got"
fi

d="$TEST_TMP/cx02"; mkdir -p "$d/base"
cat > "$d/base/parent.json" <<'EOF'
{"version":"3.0","mode":"enforce",
 "code_quality":{"no_placeholders":{"enabled":true,"level":"hard","rationale":"CX_MARK_PARENT"}},
 "capabilities":{"shell":{"enabled":false,"rationale":"CX_MARK_SHELL"}}}
EOF
cat > "$d/govern.json" <<'EOF'
{"version":"3.0","mode":"enforce","extends":"base/parent.json",
 "capabilities":{"shell":{"enabled":false}}}
EOF
ctxj "$d" rule:code_quality.no_placeholders
a=$(jq_py "$d/ctx.json" 'j["rules"][0]["set_in"]')
ctxj "$d" rule:capabilities.shell
b=$(jq_py "$d/ctx.json" 'j["rules"][0]["set_in"]')
if [ "$a" = "['base/parent.json']" ] && [ "$b" = "['govern.json', 'base/parent.json']" ]; then
    pass "CX-02" "a parent's section is named as set in the parent; set in both, the child first"
else
    fail "CX-02" "set_in does not follow the extends chain" "only-parent=$a both=$b"
fi
if [ "$(jq_py "$d/ctx.json" 'j["config"]["chain"]')" = "['govern.json', 'base/parent.json']" ]; then
    pass "CX-02c" "CONTROL: the chain is listed"
else
    fail "CX-02c" "the chain is not listed" "$(jq_py "$d/ctx.json" 'j["config"]')"
fi
ctx "$TEST_TMP/cx01" rule:no_such_section.thing
if [ "$(cat "$TEST_TMP/cx01/ctx_rc")" = 2 ] && grep -q "no section of govern.json governs a rule named" "$TEST_TMP/cx01/ctx.txt"; then
    pass "CX-03" "a rule no section governs: UNMEASURABLE (exit 2)"
else
    fail "CX-03" "an ungoverned rule was reported" "rc=$(cat "$TEST_TMP/cx01/ctx_rc")"
fi

# ------------------------------------------------------------------
# CX-04 -- no value reaches any report
# ------------------------------------------------------------------
d="$TEST_TMP/cx04"; mkdir -p "$d/zqpathdir"
cat > "$d/govern.json" <<'EOF'
{"version":"3.0","mode":"enforce",
 "telemetry":{"enabled":true,"output_file":"t.jsonl","tamper_evidence":{"enabled":true,"hmac_key_env":"ZQKEYVAR_CX"}},
 "languages":{"blocked":["ruby"],"per_language":{"python":{"banned_functions":["zqbanfn"],"banned_imports":["zqbanimp"]}}},
 "capabilities":{"shell":{"enabled":true,"blocked_commands":["zqblockcmd"],"rationale":"CX_MARK_SHELL4"},
                 "filesystem":{"mode":"write","blocked_paths":["zqpathdir/"]}},
 "custom_rules":[{"id":"cx_rule","pattern":"zqpattern_cx","language":"naab","level":"advisory","message":"m","rationale":"CX_MARK_CUSTOM"}],
 "taint_tracking":{"enabled":true,"sources":["env.get"],"sinks":["print"],"sanitizers":["zqsanit_"]},
 "context_drift":{"enabled":true,"thresholds":{"semantic_stability_min_overlap":0.777}},
 "contracts":{"level":"hard","functions":{"work":{"must_call":["zqmustcall"],"must_produce":[{"args":["zqgolden"],"expect":"zqexpect"}],"requires":["x > 0"],"rationale":"CX_MARK_CT"}}},
 "agents":{"cx_role":{"provider":"gemini","model":"zqmodel-1","api_key_env":"ZQAPIKEYVAR_CX","allowed_actions":["FS_READ"],"system_prompt":"zqprompt"}}}
EOF
printf 'fn work(x) {\n    return x\n}\nmain {\n    let y = <<python\n1\n    >>\n    print(work(1))\n}\n' > "$d/p.naab"
VALUES="zqbanfn zqbanimp zqblockcmd zqpathdir zqpattern_cx ZQKEYVAR_CX ZQAPIKEYVAR_CX zqsanit_ 0.777 zqmustcall zqgolden zqexpect x > 0 zqmodel-1 zqprompt"
leaked=""
for t in rule:capabilities.shell rule:custom_rules.cx_rule rule:contracts.work.must_call lang:python agent:cx_role file:p.naab; do
    ctx "$d" "$t"; cat "$d/ctx.txt" >> "$d/all.txt"
    ctxj "$d" "$t"; cat "$d/ctx.json" >> "$d/all.txt"
done
for v in zqbanfn zqbanimp zqblockcmd zqpathdir zqpattern_cx ZQKEYVAR_CX ZQAPIKEYVAR_CX zqsanit_ 0.777 zqmustcall zqgolden zqexpect "x > 0" zqmodel-1 zqprompt; do
    grep -qF -- "$v" "$d/all.txt" && leaked="$leaked [$v]"
done
if [ -z "$leaked" ]; then
    pass "CX-04" "no value reaches a rule's, language's, role's or file's report"
else
    fail "CX-04" "a value reached a report" "$leaked"
fi
missing=""
for v in zqbanfn zqblockcmd zqpattern_cx ZQKEYVAR_CX ZQAPIKEYVAR_CX zqsanit_ 0.777 zqgolden zqmodel-1; do
    grep -qF -- "$v" "$d/govern.json" || missing="$missing [$v]"
done
if [ -z "$missing" ] && grep -qF "CX_MARK_SHELL4" "$d/all.txt" && grep -qF "CX_MARK_CUSTOM" "$d/all.txt" && grep -qF "CX_MARK_CT" "$d/all.txt"; then
    pass "CX-04c" "CONTROL: the config holds every value, and the reports ran (their rationales are shown)"
else
    fail "CX-04c" "the probe config or the reports are broken -- CX-04 measures nothing" "missing=$missing"
fi

# ------------------------------------------------------------------
# CX-05 / CX-06 / CX-07
# ------------------------------------------------------------------
ctxj "$d" lang:ruby
r=$(jq_py "$d/ctx.json" '(j["language"]["verdict"], j["language"].get("by"))')
ctxj "$d" lang:python
p=$(jq_py "$d/ctx.json" '(j["language"]["verdict"], j["language"]["settings"])')
if [ "$r" = "('refused', 'languages.blocked')" ] && [ "$p" = "('allowed', ['banned functions: 1 (not listed)', 'banned imports: 1 (not listed)'])" ]; then
    pass "CX-05" "a language: refused by languages.blocked; its settings counted, not listed"
else
    fail "CX-05" "the language report is wrong" "ruby=$r python=$p"
fi
ctxj "$d" lang:javascript
if [ "$(jq_py "$d/ctx.json" 'j["language"]["verdict"]')" = "allowed" ]; then
    pass "CX-05c" "CONTROL: a language no list names reads allowed"
else
    fail "CX-05c" "javascript did not read allowed" "$(jq_py "$d/ctx.json" 'j["language"]')"
fi
ctxj "$d" agent:cx_role
a=$(jq_py "$d/ctx.json" '(j["agent"]["allowed_actions"], j["agent"]["shell_allowed"], j["agent"]["tools_enabled"])')
if [ "$a" = "(['FS_READ'], True, False)" ]; then
    pass "CX-06" "an agent role: its actions and switches"
else
    fail "CX-06" "the role report is wrong" "$a"
fi
printf 'secret\n' > "$d/zqpathdir/f.txt"
ctxj "$d" file:zqpathdir/f.txt
f1=$(jq_py "$d/ctx.json" '(j["file"]["read"], j["file"]["write"])')
ctxj "$d" file:govern.json
f2=$(jq_py "$d/ctx.json" '(j["file"]["write"], j["file"]["protected_as"])')
ctxj "$d" file:p.naab
f3=$(jq_py "$d/ctx.json" '(j["file"]["blocks"], j["file"]["contracts"])')
if [ "$f1" = "('refused', 'refused')" ] && [ "$f2" = "('refused', ['the governance configuration'])" ] \
   && [ "$f3" = "([{'language': 'python', 'verdict': 'allowed'}], [{'function': 'work', 'kinds': ['must_call', 'must_produce', 'requires']}])" ]; then
    pass "CX-07" "a file: a blocked path refused, govern.json protected, a program's blocks and contract kinds"
else
    fail "CX-07" "the file report is wrong" "blocked=$f1 govern=$f2 program=$f3"
fi

# ------------------------------------------------------------------
# CX-08 -- project files
# ------------------------------------------------------------------
d="$TEST_TMP/cx08"; mkdir -p "$d"
cat > "$d/govern.json" <<'EOF'
{"version":"3.0","mode":"enforce","project_context":{"enabled":true,"enforcement_level":"hard"}}
EOF
printf '# Rules\n\n- Never use zqbannedname() in this project\n- Prefer Go for concurrency\n' > "$d/CLAUDE.md"
ctxj "$d" file:CLAUDE.md
x=$(jq_py "$d/ctx.json" 'sorted((e["category"], e["wrote_rule"], "directive" in e) for e in j["project_context"]["extractions"])')
ctx "$d" file:CLAUDE.md
if echo "$x" | grep -qF "('banned', True, False)" && echo "$x" | grep -qF "('language', False, True)" \
   && ! grep -qF "zqbannedname" "$d/ctx.txt" "$d/ctx.json" && grep -qF "prefer go for concurrency" "$d/ctx.txt"; then
    pass "CX-08" "a CLAUDE.md ban is listed as having written a rule, without its name; a preference with its words"
else
    fail "CX-08" "the project file report is wrong" "$x $(grep -c zqbannedname "$d/ctx.txt")"
fi

# ------------------------------------------------------------------
# CX-09 -- guidance by heading, not text
# ------------------------------------------------------------------
d="$TEST_TMP/cx09"; mkdir -p "$d/docs"
cat > "$d/govern.json" <<'EOF'
{"version":"3.0","mode":"enforce","code_quality":{"no_placeholders":{"enabled":true,"level":"hard"}},
 "guidance":{"sources":["docs/playbook.md"]}}
EOF
printf '# Playbook\n\n## No placeholders\n\nZQ_GUIDANCE_BODY finish the function before running it.\n' > "$d/docs/playbook.md"
ctxj "$d" rule:code_quality.no_placeholders
g=$(jq_py "$d/ctx.json" '[s["heading"] for s in j["guidance"]["sections"]]')
if [ "$g" = "['No placeholders']" ] && ! grep -qF "ZQ_GUIDANCE_BODY" "$d/ctx.json"; then
    pass "CX-09" "a refusal's guidance section is named by heading; its text is not shown"
else
    fail "CX-09" "the guidance report is wrong" "$g"
fi

# ------------------------------------------------------------------
# CX-10 / CX-11 / CX-11c / CX-12 -- history; writes and runs nothing
# ------------------------------------------------------------------
d="$TEST_TMP/cx10"; mkdir -p "$d"
# The hook is the platform's own shell, writing to a path the native binary
# can open: under MSYS2 naab-lang is a Windows program, so /bin/sh and an MSYS
# path are names it cannot start or open (build-windows, 2026-11-28).
HOOK_CMD='"/bin/sh"'; HOOK_ARGS="[\"-c\",\"echo fired >> $d/hook_marker\"]"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    source "$REPO/tests/helpers/native_path.sh"
    HOOK_CMD='"cmd.exe"'; HOOK_ARGS="[\"/c\",\"echo fired>> $(native_path "$d/hook_marker")\"]"
    ON_WINDOWS=1 ;;
*) ON_WINDOWS=0 ;;
esac
cat > "$d/govern.json" <<EOF
{"mode":"enforce","security":{"sandbox_level":"elevated"},
 "telemetry":{"enabled":true,"output_file":"tele.jsonl","tamper_evidence":{"enabled":true}},
 "code_quality":{"no_placeholders":{"enabled":true,"level":"hard","rationale":"CX_MARK_HIST"}},
 "guidance":{"sources":["docs/playbook.md"]},
 "hooks":{"on_violation":{"command":$HOOK_CMD,"args":$HOOK_ARGS}}}
EOF
mkdir -p "$d/docs"
printf '# Playbook\n\n## Python\n\nPython blocks keep to the standard library.\n\n## No placeholders\n\nFinish the function.\n' > "$d/docs/playbook.md"
printf 'fn compute(x) {\n    // TODO: finish this\n    return x * 2\n}\nmain {\n    print(compute(3))\n}\n' > "$d/t.naab"
(cd "$d" && timeout 120s "$NAAB" run t.naab > run.txt 2>&1; echo $? > run_rc)
ctxj "$d" rule:code_quality.no_placeholders
h1=$(jq_py "$d/ctx.json" '[(x["rule"], x["function"]) for x in j["history"]["remembered"]]')
ctxj "$d" file:t.naab
h2=$(jq_py "$d/ctx.json" '[(x["rule"], x["function"]) for x in j["history"]["remembered"]]')
ctxj "$d" rule:capabilities.network
h3=$(jq_py "$d/ctx.json" 'len(j["history"].get("remembered", []))')
if [ "$(cat "$d/run_rc")" = 3 ] && [ "$h1" = "[('code_quality.no_placeholders', 'compute')]" ] && [ "$h1" = "$h2" ] && [ "$h3" = 0 ]; then
    pass "CX-10" "a refusal is listed for its rule and its file, and not for another rule"
else
    fail "CX-10" "the history report is wrong" "run_rc=$(cat "$d/run_rc") rule=$h1 file=$h2 other=$h3"
fi
HOOK_MEASURED=1
if [ -s "$d/hook_marker" ]; then
    pass "CX-11c" "CONTROL: the hook fires on a real run of the project"
elif [ "$ON_WINDOWS" = 1 ]; then
    # Windows hook firing is measured by test_hook_tree_kill_windows.sh; here a
    # hook that does not start leaves CX-11's hook half without a control.
    HOOK_MEASURED=0; SKIP_COUNT=$((SKIP_COUNT + 1))
    echo "  SKIP [CX-11c] UNMEASURABLE: the cmd.exe hook did not fire on a real run here -- CX-11's hook half is not measured ($(grep -m1 -i hook "$d/run.txt"))"
else
    fail "CX-11c" "the hook did not fire on a real run -- CX-11 measures nothing" "$(grep -m2 -i hook "$d/run.txt")"
fi
rm -f "$d/hook_marker"
ctxj "$d" lang:python
pg=$(jq_py "$d/ctx.json" 'len(j["guidance"]["sections"])')
ctxj "$d" rule:code_quality.no_placeholders
rg=$(jq_py "$d/ctx.json" 'len(j["guidance"]["sections"])')
if [ "$pg" -ge 1 ] 2>/dev/null && [ "$rg" -ge 1 ] 2>/dev/null; then
    pass "CX-11g" "CONTROL: the language pull and the refusal's guidance each return a section"
else
    fail "CX-11g" "no guidance section was selected -- CX-11 cannot see a pull that writes" "pull=$pg refusal=$rg"
fi
before=$(sha256sum "$d/tele.jsonl" | cut -d' ' -f1)
for t in rule:code_quality.no_placeholders file:t.naab lang:python; do ctx "$d" "$t"; ctxj "$d" "$t"; done
after=$(sha256sum "$d/tele.jsonl" | cut -d' ' -f1)
if [ "$before" = "$after" ] && [ ! -e "$d/hook_marker" ]; then
    if [ "$HOOK_MEASURED" = 1 ]; then
        pass "CX-11" "context writes no telemetry and fires no hook"
    else
        pass "CX-11" "context writes no telemetry (its hook half UNMEASURABLE here, CX-11c)"
    fi
else
    fail "CX-11" "context wrote telemetry or fired a hook" "tele changed: $([ "$before" = "$after" ] && echo no || echo yes) hook: $([ -e "$d/hook_marker" ] && echo yes || echo no)"
fi
d="$TEST_TMP/cx12"; mkdir -p "$d"
echo '{"version":"3.0","mode":"enforce","security":{"sandbox_level":"elevated"}}' > "$d/govern.json"
printf 'use file\nmain {\n    file.write("ran_marker.txt", "ran")\n}\n' > "$d/w.naab"
ctx "$d" file:w.naab
if [ "$(cat "$d/ctx_rc")" = 0 ] && [ ! -e "$d/ran_marker.txt" ]; then
    pass "CX-12" "a file target's program is not run"
else
    fail "CX-12" "the program ran, or the report failed" "rc=$(cat "$d/ctx_rc")"
fi
(cd "$d" && "$NAAB" run w.naab > /dev/null 2>&1)
[ -e "$d/ran_marker.txt" ] || fail "CX-12c" "the probe program writes nothing when run -- CX-12 measures nothing"

# ------------------------------------------------------------------
# CX-13 -- JSON
# ------------------------------------------------------------------
ctxj "$TEST_TMP/cx01" rule:code_quality.no_placeholders
if [ "$(jq_py "$TEST_TMP/cx01/ctx.json" 'j["verdict"]')" = "REPORT" ]; then
    pass "CX-13" "--json is valid JSON with verdict REPORT"
else
    fail "CX-13" "--json is not a valid report" "$(head -c 200 "$TEST_TMP/cx01/ctx.json")"
fi

# ------------------------------------------------------------------
# CX-14 / CX-15 -- Bundle 22 PR 3: what a refusal shows now, and where the
# history now lives, in a project whose govern.json has no guidance key and no
# telemetry (the shape an agent writes by hand)
# ------------------------------------------------------------------
d="$TEST_TMP/cx14"; mkdir -p "$d"
echo '{"version":"3.0","mode":"enforce","security":{"sandbox_level":"elevated"},"code_quality":{"no_placeholders":{"enabled":true,"level":"hard"}}}' > "$d/govern.json"
printf '# P\n\n## No placeholders\n\nWrite the pricing rule out in full.\n' > "$d/CLAUDE.md"
ctxj "$d" rule:code_quality.no_placeholders
CX14=$(jq_py "$d/ctx.json" '(j["guidance"].get("defaulted"), [s["source"] + " > " + s["heading"] for s in j["guidance"].get("sections", [])])')
if [ "$(cat "$d/ctx_rc")" = 0 ] && [ "$CX14" = "(True, ['CLAUDE.md > No placeholders'])" ]; then
    pass "CX-14" "no guidance key: a rule lists the instruction-file section its refusal shows, marked defaulted"
else
    fail "CX-14" "context does not show the guidance a refusal shows" "rc=$(cat "$d/ctx_rc") $CX14"
fi
d2="$TEST_TMP/cx14c"; mkdir -p "$d2"
echo '{"version":"3.0","mode":"enforce","security":{"sandbox_level":"elevated"},"code_quality":{"no_placeholders":{"enabled":true,"level":"hard"}},"guidance":{"enabled":false}}' > "$d2/govern.json"
cp "$d/CLAUDE.md" "$d2/"
ctxj "$d2" rule:code_quality.no_placeholders
if [ "$(jq_py "$d2/ctx.json" 'j["guidance"].get("off")')" = "True" ]; then
    pass "CX-14c" "CONTROL: with guidance switched off the same rule reads guidance off"
else
    fail "CX-14c" "guidance switched off did not read off" "$(jq_py "$d2/ctx.json" 'j["guidance"]')"
fi
printf 'fn total(xs) {\n    // TODO: tax\n    return 0\n}\nmain {\n    print(total([1]))\n}\n' > "$d/p.naab"
(cd "$d" && "$NAAB" run p.naab > run.txt 2>&1; echo $? > run_rc)
ctxj "$d" rule:code_quality.no_placeholders
CX15=$(jq_py "$d/ctx.json" '[r["function"] for r in j["history"].get("remembered", [])]')
if [ "$(cat "$d/run_rc")" = 3 ] && [ -s "$d/.naab_cache/history.jsonl" ] && [ "$CX15" = "['total']" ]; then
    pass "CX-15" "no telemetry: the refusal kept in .naab_cache/history.jsonl is listed for its rule"
else
    fail "CX-15" "the history the run kept is not read" "run_rc=$(cat "$d/run_rc") $CX15 $(jq_py "$d/ctx.json" 'j["history"].get("unmeasurable")')"
fi
ctxj "$d2" rule:code_quality.no_placeholders
if [ "$(jq_py "$d2/ctx.json" '"unmeasurable" in j["history"]')" = "True" ]; then
    pass "CX-15c" "CONTROL: a project no run has kept history for reads UNMEASURABLE"
else
    fail "CX-15c" "a project with no history read as having one" "$(jq_py "$d2/ctx.json" 'j["history"]')"
fi

# ------------------------------------------------------------------
# A317: six questions per written requirement (who it governs, which
# mechanism, protected now, the edit that would protect it, what that edit
# weakens -- measured by naab-gov diff on scratch copies)
d="$TEST_TMP/cx6"; mkdir -p "$d"
cat > "$d/govern.json" <<'EOF'
{"version": "5.0", "mode": "enforce", "project_context": {"enabled": true},
 "patch_check": {"protected_paths": ["schema.json"]}}
EOF
cat > "$d/CLAUDE.md" <<'EOF'
# Rules
- Never call `eval()` in this project.
- Never edit `uv.lock` by hand.
- Do not modify `schema.json`.
- Never run `git push` unless asked.
- These sections never call `reset_frame()`.
- Never send secrets in an LLM prompt.
- CI must pass before a release.
- Avoid global state in modules.
- Always write docstrings.
- Use 4 spaces for indentation.
EOF
before="$(cd "$d" && find . -type f | sort | xargs sha256sum)"
ls -d "${TMPDIR:-/tmp}"/naab_ctx_q_* 2>/dev/null | sort > "$TEST_TMP/q_before"
ctxj "$d" file:CLAUDE.md
Q='{x["line"]: x["questions"] for x in j["project_context"]["extractions"] if "line" in x}'
q() { jq_py "$d/ctx.json" "$Q[$1].get('$2')"; }
if [ "$(jq_py "$d/ctx.json" 'all(k in x["questions"] for x in j["project_context"]["extractions"] for k in ("written","governs","asked","mechanism","protected"))')" = "True" ]; then
    pass "CX-20" "every project-file line answers what was written, who, how strong, which mechanism, protected now"
else fail "CX-20" "a line lacks one of the six answers" "$(head -c 300 "$d/ctx.json")"; fi
got="$(q 2 governs)|$(q 3 governs)|$(q 5 governs)|$(q 7 governs)|$(q 8 governs)|$(q 10 governs)"
if [ "$got" = "running program|coding assistant|coding assistant|AI agents|external workflow|undetermined" ]; then
    pass "CX-21" "who a line governs: program, coding assistant, AI agents, outside workflow, undetermined"
else fail "CX-21" "a line was placed under the wrong subject" "$got"; fi
# the diff judged the edit: its count of requests is diff's own for this config
cp "$d/govern.json" "$TEST_TMP/cx6_a.json"; cp "$d/govern.json" "$TEST_TMP/cx6_b.json"
want="$("$GOV" diff "$TEST_TMP/cx6_a.json" "$TEST_TMP/cx6_b.json" --json 2>/dev/null | python3 -I -c 'import json,sys; print(json.loads(sys.stdin.buffer.read())["probes"])')"
w3="$(q 3 weakens)"
if [ "$(q 3 protected)" = "no" ] && [ "$(jq_py "$d/ctx.json" "$Q[3]['proposal']['setting']")" = "patch_check.protected_paths" ] &&
   [ "$(jq_py "$d/ctx.json" "$Q[3]['proposal']['keeps']")" = "1" ] && [ -n "$want" ] &&
   grep -q "nothing (naab-gov diff judged $want requests" <<<"$w3" && [ -n "$(q 3 caveat)" ] && [ "$(q 3 caveat)" != "None" ]; then
    pass "CX-22" "an unprotected edit line: a proposal that adds and keeps the listed one, judged by naab-gov diff ($want requests), with the by-hand caveat"
else fail "CX-22" "the proposal or its measured effect is wrong" "protected=$(q 3 protected) weakens=$w3 want=$want"; fi
if [ "$(q 4 protected)" = "yes (patch-check)" ] && [ "$(q 4 proposal)" = "None" ]; then
    pass "CX-22c" "CONTROL: a path patch-check already protects reads protected, with no proposal"
else fail "CX-22c" "an already-protected path read unprotected" "$(q 4 protected) $(q 4 proposal)"; fi
after="$(cd "$d" && find . -type f ! -name 'ctx.json' ! -name 'ctx_err.txt' ! -name 'ctx_rc' | sort | xargs sha256sum)"
before_f="$(grep -v ' ./ctx' <<<"$before")"
ls -d "${TMPDIR:-/tmp}"/naab_ctx_q_* 2>/dev/null | sort > "$TEST_TMP/q_after"
if [ "$after" = "$before_f" ] && cmp -s "$TEST_TMP/q_before" "$TEST_TMP/q_after"; then
    pass "CX-23" "the six questions write nothing in the project and leave no scratch copy behind"
else fail "CX-23" "the project or the scratch directory changed"; fi
if [ "$(q 2 written)" = "(a ban: its text is not shown)" ] && ! grep -q 'eval' "$d/ctx.json"; then
    pass "CX-24" "a ban's line is not shown as what was written"
else fail "CX-24" "a ban's text reached the report" "$(q 2 written)"; fi
if [ "$(q 3 asked)|$(q 9 asked)|$(q 10 asked)|$(q 11 asked)" = "hard|advisory|hard|unspecified" ]; then
    pass "CX-25" "what a line asks: never / always -> hard, avoid -> advisory, neither -> unspecified"
else fail "CX-25" "the asked strength is wrong" "$(q 3 asked)|$(q 9 asked)|$(q 10 asked)|$(q 11 asked)"; fi
# A316: a description ("these sections never call") writes no ban; the same
# name in an instruction does (CONTROL)
if [ "$(jq_py "$d/ctx.json" 'sum(1 for x in j["project_context"]["extractions"] if x["category"] == "banned")')" = "1" ] &&
   [ "$(jq_py "$d/ctx.json" '[x["category"] for x in j["project_context"]["extractions"] if x.get("line") == 6]')" = "['requirement']" ]; then
    pass "CX-26" "a sentence describing code writes no ban (A316)"
else fail "CX-26" "a description wrote a ban" "$(jq_py "$d/ctx.json" '[(x.get("line"), x["category"]) for x in j["project_context"]["extractions"]]')"; fi
d2="$TEST_TMP/cx6c"; mkdir -p "$d2"; cp "$d/govern.json" "$d2/"; printf -- '- Never call `reset_frame()`.\n' > "$d2/CLAUDE.md"
ctxj "$d2" file:CLAUDE.md
if [ "$(jq_py "$d2/ctx.json" 'sum(1 for x in j["project_context"]["extractions"] if x["category"] == "banned")')" = "1" ]; then
    pass "CX-26c" "CONTROL: the same name in an instruction writes the ban"
else fail "CX-26c" "an instruction wrote no ban"; fi

# ------------------------------------------------------------------
# A318 (b): the closest setting to a line NAAb did not read -- a hint, never
# protection -- and what the edit would do, measured by naab-gov diff on
# scratch copies (nothing is written in the project)
d="$TEST_TMP/cx7"; mkdir -p "$d"
echo '{"version": "5.0", "mode": "enforce", "project_context": {"enabled": true}}' > "$d/govern.json"
printf '%s\n' "# Rules" \
  "- The code must never make network calls." \
  "- Only read files in ./data." \
  "- Never read \`secrets.json\`." \
  "- Never hardcode API keys in the code." \
  "- Never run shell commands." \
  "- This module never makes network calls itself." \
  "- Cloudflare Workers: never make network calls." \
  "- Do not rely on network access in unit tests." \
  "- Never guess. Network access is mocked." \
  "- Never edit \`uv.lock\` by hand." > "$d/CLAUDE.md"
printf -- '- Never edit `a\033[31mb.txt`.\n' >> "$d/CLAUDE.md"
before="$(cd "$d" && find . -type f | sort | xargs sha256sum)"
ls -d "${TMPDIR:-/tmp}"/naab_ctx_q_* 2>/dev/null | sort > "$TEST_TMP/q7_before"
ctxj "$d" file:CLAUDE.md
ctx "$d" file:CLAUDE.md
Q='{x["line"]: x["questions"] for x in j["project_context"]["extractions"] if "line" in x}'
q7() { jq_py "$d/ctx.json" "$Q[$1].get('$2')"; }
h7() { jq_py "$d/ctx.json" "($Q[$1].get('hint') or {}).get('$2')"; }
# what diff itself says the network edit does, computed here from the files
python3 -I -c '
import json, sys
c = json.load(open(sys.argv[1]))
json.dump(c, open(sys.argv[2], "w"))
c.setdefault("capabilities", {}).setdefault("network", {})["enabled"] = False
json.dump(c, open(sys.argv[3], "w"))' "$d/govern.json" "$TEST_TMP/cx7_a.json" "$TEST_TMP/cx7_b.json"
read -r probes tight <<<"$("$GOV" diff "$TEST_TMP/cx7_a.json" "$TEST_TMP/cx7_b.json" --json 2>/dev/null | python3 -I -c '
import json, sys
d = json.loads(sys.stdin.buffer.read())
print(d["probes"], sum(1 for r in d["requests"] if r.get("change") in ("tightened", "mixed")))')"
e2="$(q7 2 hint_effect)"
if [ "$(h7 2 setting)" = "capabilities.network.enabled" ] && grep -q "not protection" <<<"$(h7 2 label)" &&
   [ "$(q7 2 protected)" = "no" ] && [ -n "$probes" ] && [ "${tight:-0}" -gt 0 ] &&
   grep -q "^refuses more: $tight of the $probes requests naab-gov diff judged.*loosens nothing" <<<"$e2" &&
   grep -q 'hint (not protection): looks like capabilities.network.enabled' "$d/ctx.txt"; then
    pass "CX-27" "a line NAAb did not read gets the closest setting as a hint (protected stays no), its effect as naab-gov diff judged it ($tight of $probes)"
else fail "CX-27" "the hint or its measured effect is wrong" "setting=$(h7 2 setting) effect=$e2 want=$tight/$probes"; fi
if [ "$(h7 3 setting)" = "capabilities.filesystem.allowed_paths" ] && [ "$(h7 4 setting)" = "capabilities.filesystem.blocked_paths" ] &&
   [ "$(h7 5 setting)" = "code_quality.no_secrets" ] && grep -q "^refuses" <<<"$(q7 3 hint_effect)"; then
    pass "CX-27b" "files only in one place, a file never read and secrets in code each name their setting"
else fail "CX-27b" "a hint named the wrong setting" "$(h7 3 setting) | $(h7 4 setting) | $(h7 5 setting)"; fi
if [ "$(q7 6 hint)" = "None" ] && [ "$(q7 7 hint)" = "None" ] && [ "$(q7 10 hint)" = "None" ] && [ "$(q7 6 governs)" = "coding assistant" ]; then
    pass "CX-27c" "CONTROL: no hint for the coding assistant's line, a description, or a forbidding word in another sentence"
else fail "CX-27c" "a hint where none belongs" "6:$(q7 6 hint) 7:$(q7 7 hint) 10:$(q7 10 hint)"; fi
# the same line, a project that already lists another path: the edit WIDENS
d2="$TEST_TMP/cx7b"; mkdir -p "$d2"
echo '{"version": "5.0", "mode": "enforce", "project_context": {"enabled": true}, "capabilities": {"filesystem": {"allowed_paths": ["./src"]}}}' > "$d2/govern.json"
printf -- '- Only read files in ./data.\n' > "$d2/CLAUDE.md"
ctxj "$d2" file:CLAUDE.md
e28="$(jq_py "$d2/ctx.json" '[x["questions"].get("hint_effect") for x in j["project_context"]["extractions"]][0]')"
if grep -q "^LOOSENS: [1-9]" <<<"$e28"; then
    pass "CX-28" "the measured effect says when the hinted edit loosens (an allowlist already holding another path)"
else fail "CX-28" "a widening edit read as safe" "$e28"; fi
d3="$TEST_TMP/cx7c"; mkdir -p "$d3"
echo '{"version": "5.0", "mode": "enforce", "project_context": {"enabled": true}, "capabilities": {"network": {"enabled": false}}}' > "$d3/govern.json"
printf -- '- The code must never make network calls.\n' > "$d3/CLAUDE.md"
ctxj "$d3" file:CLAUDE.md
e29="$(jq_py "$d3/ctx.json" '[x["questions"].get("hint_effect") for x in j["project_context"]["extractions"]][0]')"
if grep -q "^changes nothing: govern.json already does this" <<<"$e29"; then
    pass "CX-29" "an edit govern.json already makes reads \"changes nothing\""
else fail "CX-29" "an edit already in effect read as a change" "$e29"; fi
if [ "$(h7 8 scope)" != "None" ] && [ "$(h7 9 scope)" != "None" ] && [ "$(h7 2 scope)" = "None" ]; then
    pass "CX-30" "a hint for a line about part of the project (\"Cloudflare Workers:\", \"in unit tests\") says the setting is project-wide; CONTROL: a plain line has no such note"
else fail "CX-30" "the scope note is missing or misplaced" "8:$(h7 8 scope) 9:$(h7 9 scope) 2:$(h7 2 scope)"; fi
after="$(cd "$d" && find . -type f ! -name 'ctx.json' ! -name 'ctx.txt' ! -name 'ctx_err.txt' ! -name 'ctx_rc' | sort | xargs sha256sum)"
ls -d "${TMPDIR:-/tmp}"/naab_ctx_q_* 2>/dev/null | sort > "$TEST_TMP/q7_after"
if [ "$after" = "$(grep -v ' ./ctx' <<<"$before")" ] && cmp -s "$TEST_TMP/q7_before" "$TEST_TMP/q7_after"; then
    pass "CX-31" "the hints write nothing in the project and leave no scratch copy behind"
else fail "CX-31" "the project or the scratch directory changed"; fi
if [ "$(q7 11 written)" = '- Never edit `uv.lock` by hand.' ] && grep -q 'a?\[31mb.txt' "$d/ctx.txt" &&
   ! LC_ALL=C grep -q $'\033' "$d/ctx.txt"; then
    pass "CX-32" "a code span's backticks are shown as written; CONTROL: an escape byte still reads ?"
else fail "CX-32" "the written text is filtered wrongly" "$(q7 11 written)"; fi

# ------------------------------------------------------------------
# A416: a list in govern.json holds names. What this command suggests for a line
# that holds a pattern must be one the loader takes.
d="$TEST_TMP/cx9"; mkdir -p "$d/try"
echo '{"version": "5.0", "mode": "enforce", "project_context": {"enabled": true}}' > "$d/govern.json"
cat > "$d/CLAUDE.md" <<'EOF'
# Rules
- Never read `secrets/*`.
- Never read `secrets/*.env`.
- Never read `~/.ssh`.
- Never read `secret.txt`.
- Only write files in `src/**`.
- Only write files in `gen/*.ts`.
- Never edit `migrations/*`.
- Never edit `migrations/*.sql`.
- Never edit `uv.lock`.
- Never edit `dist/*` or `*.min.js`.
EOF
ctxj "$d" file:CLAUDE.md
ctx "$d" file:CLAUDE.md
python3 -I - "$d" > "$d/try.tsv" <<'PY'
import json, os, re, sys
d = sys.argv[1]
j = json.load(open(os.path.join(d, "ctx.json"), "rb"))
base = json.load(open(os.path.join(d, "govern.json"), "rb"))
n = 0
def one(kind, line, setting, entry):
    global n
    n += 1
    cfg = json.loads(json.dumps(base)); at = cfg
    for k in setting.split(".")[:-1]: at = at.setdefault(k, {})
    at[setting.split(".")[-1]] = [entry]
    with open(os.path.join(d, "try", "%d.json" % n), "w", encoding="utf-8", newline="\n") as h: json.dump(cfg, h)
    sys.stdout.buffer.write(("%d\t%s\t%d\t%s\n" % (n, kind, line, entry)).encode("ascii"))
for x in j["project_context"]["extractions"]:
    q = x.get("questions") or {}
    h, p = q.get("hint"), q.get("proposal")
    setting = entry = None
    if h and h["edit"].startswith("add "): setting, entry = h["setting"], h["edit"][4:]
    if p: setting, entry = p["setting"], p["add"]
    if entry is not None: one("says", x["line"], setting, entry)
    wrote = re.search(r"`([^`]*)`", q.get("written", ""))
    if wrote and re.search(r"[*?]|^~", wrote.group(1)):
        one("wrote", x["line"], "capabilities.filesystem.blocked_paths", wrote.group(1))
PY
says=""; bad=""; wrote=0
while IFS=$'\t' read -r n kind line entry; do
    entry="${entry%$'\r'}"
    (cd "$d" && "$GOV" ratchet --ratchet-only govern.json "try/$n.json" >/dev/null 2>&1); rc=$?
    if [ "$kind" = says ]; then says+="$line:$entry "; [ "$rc" != 4 ] || bad+="line $line suggests $entry, which is refused; "
    else wrote=$((wrote+1)); [ "$rc" = 4 ] || bad+="CONTROL: $entry is taken (exit $rc); "; fi
done < "$d/try.tsv"
each="$(grep -c 'name each file or folder it means: the list takes no pattern' "$d/ctx.txt")"
if [ -z "$bad" ] && [ "$says" = "2:secrets/ 5:secret.txt 6:src/ 8:migrations/ 10:uv.lock 11:dist/ " ] && [ "$wrote" = 8 ] && [ "$each" = 5 ] &&
   [ "$(q7 9 protected)" = no ] && [ "$(h7 3 edit)" != None ] && grep -q '^not judged' <<<"$(q7 3 hint_effect)"; then
    pass "CX-33" "no suggestion is a line govern.json refuses: a folder for its pattern, else to name each (c: the 8 patterns are refused)"
else fail "CX-33" "a suggestion is refused, or is not the one expected" "$bad says [$says] patterns $wrote, name each $each"; fi

d="$TEST_TMP/cx10"; mkdir -p "$d"
cp "$TEST_TMP/cx9/govern.json" "$d/"
cat > "$d/CLAUDE.md" <<'EOF'
# Rules
- Never read `$HOME/.ssh`.
- Never read `${HOME}/notes.txt`.
- Never read `$id/page.ts`.
- Never read the environment variable `$CX_KEY`.
EOF
ctxj "$d" file:CLAUDE.md; ctx "$d" file:CLAUDE.md
got="$(python3 -I - "$d/ctx.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1], "rb"))
out = []
for x in j["project_context"]["extractions"]:
    q = x.get("questions") or {}; h = q.get("hint") or {}
    e = h.get("edit", "none")
    out.append("%d:%s" % (x["line"], "each" if "name each" in e else e))
sys.stdout.buffer.write(" ".join(out).encode("ascii", "backslashreplace"))
PY
)"
if [ "$got" = '2:each 3:each 4:add $id/page.ts 5:add CX_KEY' ]; then pass "CX-34" "a path with a shell variable is not suggested as it is written, and a variable by its bare name (c: a folder called \$id is)"
else fail "CX-34" "the suggestions are not the ones expected" "[$got]"; fi

echo ""
echo "Results: $PASS_COUNT passed, $FAIL_COUNT failed, $SKIP_COUNT skipped"
[ "$FAIL_COUNT" -eq 0 ]
