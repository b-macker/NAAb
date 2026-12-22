#!/usr/bin/env bash
# ============================================================
# test_stripped_text_bypasses.sh -- code a check reads with its strings removed
# (playbook group 2: X16, X24, X34; plus the stripper's escape rules)
#
# The polyglot block checks read the block through stripStringLiterals(): string
# literals removed, so code or a path inside a string is not taken for code.
# Four ways that text hid code it should have shown (observed 2026-12-20 on
# master 663680d5, each beside its control):
#
#   X16  a Python string with a two-letter prefix (rf, fr, any case) opened
#        without its prefix being recorded, so its interpolation -- code Python
#        EVALUATES -- was stripped with the string; its triple-quoted form never
#        looked for an interpolation at all. #331 (3a1b02fb) built the
#        interpolation emission; the two-letter branch (db0aa3c0) was never
#        wired, and LC-05 probed only the table's exact prefix on a one-line
#        string.
#   ESC  the stripper's escape rule disagreed with the language's, in both
#        directions: (a) r"""...""" left its raw flag set (d0ea007a, GOV-3) for
#        the strings after it; (b) a backslash ended no string in a form whose
#        language has no escapes -- shell '...', Go `...`, C# @"..." -- so
#        'C:\' swallowed the code after it; (c) a triple-quoted string ignored
#        an escape Python has, so """x\"""" closed early.
#   X24  capabilities.shell.blocked_commands read a shell block's stripped text
#        only (b998cf26), so `bash -c "... rm -rf / ..."` ran. A326 had given
#        the strings-kept read to per_language.banned_commands only.
#   X34  six checks -- encoding, code injection, crypto, shell injection,
#        unsafe deserialization, debug artifacts -- read the stripped text
#        only, so the same pattern inside a string the code runs
#        (exec("..."), bash -c "...", hashlib.new("md5")) passed.
#
# Authority (the owner, 2026-12-20): X24 and X34 follow A326's rule -- the
# check reads the block with its strings kept as well as stripped (so a string
# that merely names a pattern is refused too: E-07 pins that); the raw-flag
# leak and the no-escape family are fixed in the stripper, the no-escape forms
# declared in the language table so LC-05 probes them; LC-05 widened to every
# prefix spelling and the triple-quoted forms (test_langconform.sh).
#
# Arms: most run `naab-gov check` (checkPolyglotSource -> checkPolyglotBlock,
# the run's own block check; static, so every language is measurable on every
# runner). R-* run naab-lang end to end; R-00 is the interpreter-alive control.
#   A  X16 interpolation           A-01..A-06 (defect)  A-00c A-07c (refused on master)
#                                  A-00s A-08s A-09s A-10s (stay strings)
#   B  raw flag / triple escape    B-01..B-04 (defect)  B-01c B-01d (controls)  B-05s
#   C  no-escape strings           C-01..C-03b (defect) C-01c C-01d C-02c C-03c  C-01s C-02s C-04s
#   D  X24 blocked_commands        D-01 D-02 (defect)   D-01c  D-01s
#   E  X34 six checks              E-01..E-07 (defect)  E-0Nc (refused as code)  E-0Ns (clean passes)
#   R  end to end                  R-01 R-03 (defect)   R-00 R-01c R-03c  R-01s (python value)
#
# Red first (observed 2026-12-20 on 663680d5): every defect arm fails; every
# control passes. Dead and mimic naab-lang stubs: exit 1 (R-00, R-01).
#
# Kill table (each mutant observed 2026-12-20 to turn its arms red; run by
# hand in a scratch worktree, never committed). LC-05 = test_langconform.sh's
# conform probes, run for the stripper and table mutants.
#   two-letter prefix opens its string unrecorded (X16)  -> A-01..A-06, R-01; LC-05 (32)
#   triple-quoted string reads no prefix                 -> A-05, A-06, A-07c; LC-05 (20)
#   raw flag set by the prefix, openers only set it      -> B-01, B-02, B-06; LC-05 (2)
#     (the prefix-site set alone is EQUIVALENT: every opener assigns the flag)
#   python r-strings raw again (table)                   -> B-06, T-01
#   triple-quote escape skipped                          -> B-03, B-04; LC-05 (2)
#   python triple quotes take no escapes (table)         -> B-03, B-04, T-01
#   shell '...' / go `...` / c# @"..." not raw (table)   -> C-01 / C-02 / C-03, C-03b; T-01
#   unless_prefix ignored ($'...' read raw)              -> C-01e; LC-05 (3)
#   prefix ignored (every c# "..." read raw)             -> C-03d
#   stripper never asks the table                        -> C-01, C-02, C-03, C-03b; LC-05 (7)
#   backtick opener never asks the table                 -> C-02; LC-05 (2)
#   naab-gov languages omits raw_strings                 -> T-01
#   blocked_commands reads the stripped text only (X24)  -> D-01, D-02
#   encoding / deserialization / debug artifacts /
#     shell injection / code injection / crypto read the
#     stripped text only (X34)                           -> E-01 / E-02, E-07, R-03 / E-03 / E-04 / E-05 / E-06
#   a caller stops passing the strings-kept text
#     (encoding, deserialization, shell injection,
#     debug artifacts)                                   -> E-01 / E-02, E-07, R-03 / E-04 / E-03
# Word bounds (A331, observed 2026-12-21, each built alone and the suite run):
#   the shell block back to a plain substring test       -> W-01, W-06, W-07
#   process.run's check back to a substring              -> W-P1
#   the reload ratchet judging a replacement by substring -> W-R1
#   no end bound on an entry                              -> W-01, W-R1, W-P1
#   an empty entry skipped at the shell block             -> W-08
# A table mutant shrinks LC-05's own probe set (it is generated from the table),
# so LC-05 passes under it: T-01 is the arm that pins the table.
#
# Usage: test_stripped_text_bypasses.sh [path/to/naab-lang] (naab-gov beside
# it, or NAAB_GOV). Exit 1 on any FAIL; 0 otherwise, UNMEASURABLE printed.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${1:-${NAAB:-$SCRIPT_DIR/../../build/naab-lang}}"
NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
case "$GOV" in /*) ;; *) GOV="$(cd "$(dirname "$GOV")" && pwd)/$(basename "$GOV")" ;; esac
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_stb_XXXXXX")
trap 'rm -rf "$W"' EXIT

PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | grep -v "OS confinement" | tail -6 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

for b in "$NAAB" "$GOV"; do [ -x "$b" ] || { echo "UNMEASURABLE: not built: $b"; exit 1; }; done
V=$("$GOV" check 2>&1 || true); grep -q "Usage: naab-gov check" <<<"$V" || { echo "UNMEASURABLE: $GOV is not naab-gov"; exit 1; }

# --- static arms: naab-gov check under a config, the code in a file ---------
# gc ID LANG CONFIG_JSON CODE_PRINTF -> RC, OUT
n=0
gc() { n=$((n+1)); local d="$W/g$n"; mkdir -p "$d"; printf '%s\n' "$3" > "$d/govern.json"; printf "$4" > "$d/code.txt"
    RC=0; OUT=$(cd "$d" && "$GOV" check --language "$2" --file code.txt --config govern.json 2>&1) || RC=$?; }
# refused ID DESC RULE -- after gc: exit 3 and the rule named
refused() { if [ "$RC" = 3 ] && grep -qF -- "$3" <<<"$OUT"; then pass "$1" "$2"; else fail "$1" "$2 (rc=$RC, want 3 and '$3')" "$OUT"; fi; }
# admitted ID DESC RULE -- after gc: exit 0 and the rule not named as failed
admitted() { if [ "$RC" = 0 ] && ! grep -qF -- "$3" <<<"$OUT"; then pass "$1" "$2"; else fail "$1" "$2 (rc=$RC, want 0 and no '$3')" "$OUT"; fi; }

E='"version":"5.0","mode":"enforce"'
BAN() { printf '{%s,"languages":{"per_language":{"%s":{"banned_functions":["%s"]}}}}' "$E" "$1" "$2"; }
BF=banned_functions
PYB=$(BAN python 'zzz_forbidden(')

# --- A: X16, an interpolation in a two-letter-prefix string is code ---------
gc A-00c python "$PYB" 'x = f"a {zzz_forbidden()} b"\n';         refused  A-00c "f-string interpolation is code (control, holds on master)" $BF
gc A-00s python "$PYB" 'x = f"zzz_forbidden() is text"\n';        admitted A-00s "the rest of an f-string stays a string" $BF
gc A-01 python "$PYB" 'x = rf"a {zzz_forbidden()} b"\n';          refused  A-01 "rf-string interpolation is code" $BF
gc A-02 python "$PYB" "x = fr'a {zzz_forbidden()} b'\n";          refused  A-02 "fr-string interpolation is code" $BF
gc A-03 python "$PYB" 'x = RF"a {zzz_forbidden()} b"\n';          refused  A-03 "RF (upper case) interpolation is code" $BF
gc A-04 python "$PYB" 'x = fR"a {zzz_forbidden()} b"\n';          refused  A-04 "fR (mixed case) interpolation is code" $BF
gc A-05 python "$PYB" 'x = rf"""a {zzz_forbidden()} b"""\n';      refused  A-05 'rf""" triple-quoted interpolation is code' $BF
gc A-06 python "$PYB" "x = fr'''a {zzz_forbidden()} b'''\n";      refused  A-06 "fr''' triple-quoted interpolation is code" $BF
gc A-07c python "$PYB" 'x = f"""a {zzz_forbidden()} b"""\n';      refused  A-07c 'f""" interpolation is code (control, holds on master)' $BF
gc A-08s python "$PYB" 'x = rf"zzz_forbidden() is text"\n';       admitted A-08s "the rest of an rf-string stays a string" $BF
gc A-09s python "$PYB" 'x = rf"""zzz_forbidden() text"""\n';      admitted A-09s 'the rest of an rf""" string stays a string' $BF
gc A-10s python "$PYB" 'x = rb"{zzz_forbidden()} text"\n';        admitted A-10s "rb (bytes) braces are text, not an interpolation" $BF

# --- B: the raw flag and the triple-quote escape -----------------------------
gc B-01 python "$PYB" 'a = r"""x"""\ns = "q\\""; zzz_forbidden()\nt = "z"\n';   refused B-01 'code after r"""...""" and an escaped quote is code' $BF
gc B-01c python "$PYB" 'a = """x"""\ns = "q\\""; zzz_forbidden()\nt = "z"\n';  refused B-01c 'the same without the r is refused (control, holds on master)' $BF
gc B-01d python "$PYB" 'a = r"x"\ns = "q\\""; zzz_forbidden()\nt = "z"\n';      refused B-01d 'the same after a one-line raw string (control, holds on master)' $BF
gc B-02 python "$PYB" "a = r'''x'''\ns = 'q\\\\''; zzz_forbidden()\nt = 'z'\n"; refused B-02 "code after r'''...''' and an escaped quote is code" $BF
gc B-03 python "$PYB" 'a = """x\\""""\nzzz_forbidden()\nq = "x"\n';            refused B-03 'an escaped quote does not end """...""" early' $BF
gc B-04 python "$PYB" "a = '''x\\\\''''\nzzz_forbidden()\nq = 'x'\n";          refused B-04 "an escaped quote does not end '''...''' early" $BF
gc B-05s python "$PYB" 'a = r"""zzz_forbidden() text"""\n';                       admitted B-05s 'a raw triple-quoted string stays a string' $BF
# GOV-3 (d0ea007a) made every r-prefixed string raw; in Python r"a\"b" is a\"b --
# the backslash still stops the quote from closing it -- so the stripper closed
# the string at \" and the next quote opened one that swallowed the code.
gc B-06 python "$PYB" 'x = r"a\\"b"; zzz_forbidden(); y = "c"\n';        refused  B-06 'python: \" does not close an r-string' $BF
gc B-06c python "$PYB" 'x = "a\\"b"; zzz_forbidden(); y = "c"\n';        refused  B-06c 'python: the same without the r (control, holds on master)' $BF
RSB=$(BAN rust 'zzz_forbidden(')
gc B-06r rust "$RSB" 'let x = r"C:\\"; zzz_forbidden(); let y = "c";\n'; refused  B-06r 'rust: r"C:\" stays raw -- its quote closes it (control, holds on master)' $BF

# --- C: strings whose language has no escapes --------------------------------
SHB=$(BAN shell 'zzz_forbidden'); GOB=$(BAN go 'zzz_forbidden('); CSB=$(BAN csharp 'zzz_forbidden('); JSB=$(BAN javascript 'zzz_forbidden(')
gc C-01 shell "$SHB" "p='C:\\\\'\nzzz_forbidden\nq=\"x\"\n";          refused  C-01 "shell: a backslash does not escape inside '...'" $BF
gc C-01c shell "$SHB" "p='C:'\nzzz_forbidden\nq=\"x\"\n";             refused  C-01c "shell: the same without the backslash (control)" $BF
gc C-01d shell "$SHB" 'p="C:\\""\nzzz_forbidden\nq="x"\n';             refused  C-01d 'shell: an escaped quote inside "..." still escapes (control)' $BF
gc C-01s shell "$SHB" "p='zzz_forbidden is text'\n";                   admitted C-01s "shell: '...' text stays a string" $BF
gc C-01e shell "$SHB" "p=\$'C:\\\\' zzz_forbidden'\nq=\"x\"\n";          admitted C-01e "shell: \$'...' DOES take escapes, so the word after \\' is inside the string (control)" $BF
gc C-02 go "$GOB" 'p := `C:\\`\nzzz_forbidden()\nq := "x"\n';          refused  C-02 'go: a backslash does not escape inside `...`' $BF
gc C-02c go "$GOB" 'p := `C:`\nzzz_forbidden()\nq := "x"\n';           refused  C-02c "go: the same without the backslash (control)" $BF
gc C-02s go "$GOB" 'p := `zzz_forbidden() is text`\n';                 admitted C-02s 'go: `...` text stays a string' $BF
gc C-03 csharp "$CSB" 'var p = @"C:\\";\nzzz_forbidden();\nvar q = "x";\n';        refused C-03 'c#: a backslash does not escape inside @"..."' $BF
gc C-03b csharp "$CSB" 'var p = $@"C:\\{d}\\";\nzzz_forbidden();\nvar q = "x";\n'; refused C-03b 'c#: nor inside $@"..."' $BF
gc C-03c csharp "$CSB" 'var p = "C:";\nzzz_forbidden();\nvar q = "x";\n';          refused C-03c "c#: the same with a plain string (control)" $BF
gc C-03d csharp "$CSB" 'var p = "a\\" zzz_forbidden()";\nvar q = "x";\n';          admitted C-03d 'c#: a plain "..." keeps its escapes, so the call after \" is inside it (control)' $BF
gc C-04s javascript "$JSB" 'let p = `C:\\`\nzzz_forbidden()\n`;\n';    admitted C-04s 'javascript: a backslash DOES escape in `...` (a template literal), so this is text' $BF

# --- T: the language table carries the string rules LC-05 probes -------------
# LC-05 (test_langconform.sh) generates its escape and prefix probes from
# `naab-gov languages`; with a field missing it probes less and still passes.
TBL=$("$GOV" languages 2>/dev/null)
if python3 -c '
import json,sys
t={d["canonical"]:d for d in json.loads(sys.stdin.buffer.read())}
def raw(l): return {(r["quote"],r["prefix"],r["unless_prefix"]) for r in t[l].get("raw_strings",[])}
ok = (("'"'"'","","$") in raw("shell") and ("`","","") in raw("go") and ("\"","@","") in raw("csharp")
      and ("\"","r","") in raw("rust") and not raw("python") and not raw("javascript")
      and {"rf","fr"} <= set(t["python"].get("string_prefixes",[]))
      and t["python"].get("raw_prefix_keeps_quote_escape") is True
      and t["python"].get("triple_quoted_escapes") is True
      and not t["csharp"].get("triple_quoted_escapes"))
sys.exit(0 if ok else 1)' <<<"$TBL"; then pass T-01 "naab-gov languages carries the string rules (shell, go, c#, rust raw strings; python prefixes, quote and triple-quote escapes)"
else fail T-01 "naab-gov languages lacks a string rule LC-05 probes" "$(printf '%s' "$TBL" | head -c 400)"; fi

# --- D: X24, blocked_commands in a shell block -------------------------------
SHC="{$E,\"capabilities\":{\"shell\":{\"enabled\":true,\"blocked_commands\":[\"rm -rf /\"]}}}"
BC=capabilities.shell.blocked_commands
gc D-01 shell "$SHC" 'bash -c "echo rm -rf / ; echo ok"\n';    refused  D-01 'a blocked command inside bash -c "..." is refused' $BC
gc D-02 shell "$SHC" "sh -c 'rm -rf / --no-preserve-root'\n";  refused  D-02 "a blocked command inside sh -c '...' is refused" $BC
gc D-01c shell "$SHC" 'echo rm -rf / ; echo ok\n';             refused  D-01c "the bare command is refused (control, holds on master)" $BC
gc D-01s shell "$SHC" 'echo ok\n';                             admitted D-01s "a block without the command runs" $BC

# --- W: A331, blocked_commands matches a whole command (the owner's decision of
# 2026-12-21). It was a plain substring (F17), so "su" refused every word holding
# it. Embedded words are no longer refused, related commands included (W-06,
# the decided cost, pinned); a `.` ends the name (W-05); an empty entry still
# refuses every shell block (W-08, kept as the substring test had it).
bcfg() { printf '{%s,"capabilities":{"shell":{"enabled":true,"blocked_commands":[%s]}}}' "$E" "$1"; }
gc W-01 shell "$(bcfg '"su"')" 'echo pipeline_results survived supported {sum}\n';  admitted W-01 '"su" no longer refuses words holding it (pipeline_results, survived, supported, {sum)' $BC
gc W-02c shell "$(bcfg '"su"')" 'su root -c id\n';           refused  W-02c '"su" refuses su as a command (control, holds on master)' $BC
gc W-03 shell "$(bcfg '"su"')" 'bash -c "su"\n';             refused  W-03 '"su" refuses su quoted in bash -c "su"' $BC
gc W-04 shell "$(bcfg '"su"')" '/bin/su -\n';                refused  W-04 '"su" refuses /bin/su' $BC
gc W-05 shell "$(bcfg '"mkfs"')" 'mkfs.ext4 /dev/null\n';    refused  W-05 '"mkfs" still refuses mkfs.ext4 (a . ends the name)' $BC
gc W-06 shell "$(bcfg '"kill"')" 'pkill -f naab_none\n';     admitted W-06 '"kill" no longer refuses pkill (the decided cost, pinned: list each command)' $BC
gc W-07 shell "$(bcfg '"rm -rf /"')" 'rm -rf /tmp/naab_none\n'; admitted W-07 '"rm -rf /" no longer refuses rm -rf /tmp/... (A326 rule for an entry with a space)' $BC
gc W-07c shell "$(bcfg '"rm -rf /"')" 'rm -rf / ; echo x\n';  refused  W-07c '"rm -rf /" refuses rm -rf / (control, holds on master)' $BC
gc W-08 shell "$(bcfg '""')" 'echo ok\n';                     refused  W-08 'an empty entry still refuses every shell block (kept)' $BC
# Reload ratchet: the coverage test follows the matcher. "kill" -> "ki" was a
# tightening under the substring rule (ki is in kill) and refuses nothing now.
rat() { local d="$W/$1"; mkdir -p "$d/old"; printf '%s\n' "$(bcfg "$2")" > "$d/old/govern.json"; printf '%s\n' "$(bcfg "$3")" > "$d/new.json"
    RC=0; OUT=$("$GOV" ratchet "$d/old/govern.json" "$d/new.json" --ratchet-only 2>&1) || RC=$?; }
rat wr1 '"kill"' '"ki"'
if [ "$RC" = 1 ] && grep -qF "blocked_commands" <<<"$OUT"; then pass W-R1 'ratchet: "kill" replaced by "ki" is refused (ki no longer refuses kill)'
else fail W-R1 "ratchet: kill -> ki (rc=$RC, want 1 and blocked_commands)" "$OUT"; fi
rat wr2 '"rm -rf"' '"rm"'
if [ "$RC" = 0 ]; then pass W-R2c 'ratchet: "rm -rf" replaced by "rm" is accepted (rm still refuses rm -rf; control, holds on master)'
else fail W-R2c "ratchet: rm -rf -> rm (rc=$RC, want 0)" "$OUT"; fi
rat wr3 '"su"' '"sudo"'
if [ "$RC" = 1 ] && grep -qF "blocked_commands" <<<"$OUT"; then pass W-R3c 'ratchet: "su" replaced by "sudo" is refused (control, holds on master)'
else fail W-R3c "ratchet: su -> sudo (rc=$RC, want 1)" "$OUT"; fi
rat wr4 '"curl"' '"curl", "wget"'
if [ "$RC" = 0 ]; then pass W-R4c 'ratchet: adding an entry is accepted (control)'
else fail W-R4c "ratchet: adding wget (rc=$RC, want 0)" "$OUT"; fi

# --- E: X34, six checks read the strings too (A326's rule) -------------------
ENC="{$E,\"code_quality\":{\"encoding\":{\"level\":\"hard\",\"block_unicode_bidi\":true}}}"
gc E-01 python "$ENC" 's = "user\xe2\x80\xaenimda"\n';           refused  E-01 "encoding: a bidi override inside a string is refused" code_quality.encoding
gc E-01c python "$ENC" 's = 1  # user\xe2\x80\xaenimda\n';       refused  E-01c "encoding: the same in a comment (control, holds on master)" code_quality.encoding
gc E-01s python "$ENC" 's = "user admin"\n';                     admitted E-01s "encoding: a plain string passes" code_quality.encoding
DES="{$E,\"code_quality\":{\"no_unsafe_deserialization\":{\"level\":\"hard\"}}}"
gc E-02 python "$DES" 'ns = {}\nexec("import pickle; v = pickle.loads(b)", ns)\n';  refused E-02 'deserialization: pickle.loads inside exec("...") is refused' code_quality.no_unsafe_deserialization
gc E-02c python "$DES" 'import pickle\nv = pickle.loads(b)\n';                      refused E-02c "deserialization: as code (control, holds on master)" code_quality.no_unsafe_deserialization
gc E-02s python "$DES" 'import json\nv = json.loads(b)\n';                          admitted E-02s "deserialization: json.loads passes" code_quality.no_unsafe_deserialization
DBG="{$E,\"code_quality\":{\"no_debug_artifacts\":{\"level\":\"hard\"}}}"
gc E-03 python "$DBG" 'exec("import pdb; pdb.set_trace()")\n';   refused  E-03 'debug artifacts: import pdb inside exec("...") is refused' code_quality.no_debug_artifacts
gc E-03c python "$DBG" 'import pdb\npdb.set_trace()\n';          refused  E-03c "debug artifacts: as code (control, holds on master)" code_quality.no_debug_artifacts
gc E-03s python "$DBG" 'x = 1\n';                                admitted E-03s "debug artifacts: a clean block passes" code_quality.no_debug_artifacts
SHI="{$E,\"capabilities\":{\"shell\":{\"enabled\":true}},\"restrictions\":{\"shell_injection\":{\"level\":\"hard\"}}}"
gc E-04 shell "$SHI" 'bash -c "echo at 12:00"\n';                refused  E-04 'shell injection: at 12:00 inside bash -c "..." is refused' restrictions.shell_injection
gc E-04c shell "$SHI" 'echo at 12:00\n';                         refused  E-04c "shell injection: as code (control, holds on master)" restrictions.shell_injection
gc E-04s shell "$SHI" 'echo ok\n';                               admitted E-04s "shell injection: a clean block passes" restrictions.shell_injection
CIJ="{$E,\"restrictions\":{\"code_injection\":{\"level\":\"hard\",\"block_dynamic_code_gen\":false,\"block_sql_injection_patterns\":false,\"block_command_injection\":true}}}"
gc E-05 python "$CIJ" 'ns = {}\nexec("import os", ns)\n';        refused  E-05 'code injection: import os inside exec("...") is refused' restrictions.code_injection
gc E-05c python "$CIJ" 'import os\n';                            refused  E-05c "code injection: as code (control, holds on master)" restrictions.code_injection
gc E-05s python "$CIJ" 'import math\nx = math.pi\n';             admitted E-05s "code injection: a clean block passes" restrictions.code_injection
CRY="{$E,\"restrictions\":{\"crypto\":{\"level\":\"hard\"}}}"
gc E-06 python "$CRY" 'import hashlib\nh = hashlib.new("md5", b"x")\n';  refused  E-06 'crypto: hashlib.new("md5") is refused' restrictions.crypto
gc E-06c python "$CRY" 'import hashlib\nh = hashlib.md5(b"x")\n';        refused  E-06c "crypto: hashlib.md5 as code (control, holds on master)" restrictions.crypto
gc E-06s python "$CRY" 'import hashlib\nh = hashlib.sha256(b"x")\n';     admitted E-06s "crypto: sha256 passes" restrictions.crypto
# The accepted cost of A326's rule, pinned so a later change makes it visibly:
# a string that only NAMES a pattern is refused too.
gc E-07 python "$DES" 'doc = "never call pickle.loads(b) on input"\n';   refused E-07 "a string that merely names pickle.loads( is refused (A326's rule, decided)" code_quality.no_unsafe_deserialization

# --- R: end to end through naab-lang run --------------------------------------
# run DIR -> RC, OUT (cwd = DIR)
run() { RC=0; OUT=$(cd "$1" && timeout 120 "$NAAB" run p.naab 2>&1) || RC=$?; }
rp() { local d="$W/$1"; mkdir -p "$d"; printf '%s\n' "$2" > "$d/govern.json"; printf "$3" > "$d/p.naab"; run "$d"; }
# R-00: the interpreter runs a program and prints its value (QuickJS, every runner).
rp r00 "{$E}" 'main {\n    let r = <<javascript\n"J_" + "OK"\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 0 ] && grep -q "^R=J_OK" <<<"$OUT"; then pass R-00 "naab-lang runs a program and prints a block value (interpreter-alive control)"
else fail R-00 "naab-lang did not run a JavaScript block (rc=$RC)" "$OUT"; fi
rp r01 "$PYB" 'main {\n    let r = <<python\nx = 7\nrf"{zzz_forbidden()}"\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 3 ] && grep -qF "Rule: languages.per_language" <<<"$OUT" && grep -qF "$BF" <<<"$OUT"; then pass R-01 "run: an rf-string interpolation is refused before the block runs"
else fail R-01 "run: rf interpolation (rc=$RC, want 3 and banned_functions)" "$OUT"; fi
rp r01c "$PYB" 'main {\n    let r = <<python\nx = 7\nf"{zzz_forbidden()}"\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 3 ] && grep -qF "$BF" <<<"$OUT"; then pass R-01c "run: an f-string interpolation is refused (control, holds on master)"
else fail R-01c "run: f interpolation (rc=$RC, want 3)" "$OUT"; fi
# R-01s: the same rf-string with nothing banned in it runs and returns its value.
rp r01s "$PYB" 'main {\n    let r = <<python\nx = "PY" + "_OK"\nrf"{x}"\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 0 ] && grep -q "^R=PY_OK" <<<"$OUT"; then pass R-01s "run: a clean rf-string runs and returns its value"
elif [ "$RC" = 0 ]; then unm R-01s "a <<python>> block does not return its value here"
else fail R-01s "run: a clean rf-string was refused or failed (rc=$RC)" "$OUT"; fi
rp r03 "$DES" 'main {\n    let r = <<python\nimport pickle\nb = pickle.dumps(7)\nns = {"pickle": pickle, "b": b}\nexec("v = pickle.loads(b)", ns)\nstr(ns["v"])\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 3 ] && grep -qF "code_quality.no_unsafe_deserialization" <<<"$OUT"; then pass R-03 'run: pickle.loads inside exec("...") is refused'
else fail R-03 "run: deserialization inside exec (rc=$RC, want 3)" "$OUT"; fi
rp r03c "$DES" 'main {\n    let r = <<python\nimport pickle\nb = pickle.dumps(7)\nv = pickle.loads(b)\nstr(v)\n>>\n    print("R=" + r)\n}\n'
if [ "$RC" = 3 ] && grep -qF "code_quality.no_unsafe_deserialization" <<<"$OUT"; then pass R-03c "run: pickle.loads as code is refused (control, holds on master)"
else fail R-03c "run: deserialization as code (rc=$RC, want 3)" "$OUT"; fi

# process.run's command line is judged by the same matcher (A331).
PRC=$(printf '{%s,"security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true,"blocked_commands":["su"]}}}' "$E")
rp wp1 "$PRC" 'use process\nmain {\n    let r = process.run("echo", ["survived"])\n    print("R=" + r.get("stdout"))\n}\n'
if [ "$RC" = 0 ] && grep -q "^R=survived" <<<"$OUT"; then pass W-P1 'process.run: "su" no longer refuses echo survived'
else fail W-P1 "process.run: echo survived (rc=$RC, want 0 and R=survived)" "$OUT"; fi
rp wp2c "$PRC" 'use process\nmain {\n    let r = process.run("su", ["-c", "id"])\n    print("R=ran")\n}\n'
if [ "$RC" = 3 ] && grep -qF "$BC" <<<"$OUT" && ! grep -q "^R=ran" <<<"$OUT"; then pass W-P2c 'process.run: "su" refuses su before it runs (control, holds on master)'
else fail W-P2c "process.run: su (rc=$RC, want 3 and $BC)" "$OUT"; fi

echo "== test_stripped_text_bypasses: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
