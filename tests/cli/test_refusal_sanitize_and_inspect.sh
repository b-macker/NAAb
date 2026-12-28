#!/usr/bin/env bash
# ============================================================
# test_refusal_sanitize_and_inspect.sh — WS5 terminal sanitization (A387),
# path-refusal accuracy (Finding 11), deleted-CWD diagnostics, and honest
# NAAB_APP_INSPECT=1 / naab-lang inspect disclosures (D2, D3, D4).
#
# Arms:
#   WS5-00  CONTROL: clean path refusal exits 3 and names file.list_dir + ./file.txt
#   WS5-01  A387: ANSI ESC / OSC 52 / BEL / UTF-8 C1 in refused path stripped from stderr
#   WS5-02  Unicode BiDi overrides (U+202E, U+2066) and embedded newline in refused path sanitized
#   WS5-03  Deleted CWD on bundled app exits 4 with "current working directory is unavailable",
#           NOT "govern.json was found"
#   WS5-04  Deleted CWD on naab-lang run and naab-gov lint exits 4 cleanly with accurate message
#   WS5-05  Honest inspect / NAAB_APP_INSPECT=1 disclosures for D2, D3, D4 (both default and
#           opt-in ignore_operator_proxy + reject_hardlinks) in pure printable ASCII
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
GOV="${NAAB_GOV:-$(dirname "$NAAB")/naab-gov}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
setup_isolated_trust

PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       -> /'; }

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-ws5-XXXXXX")"
trap 'teardown_isolated_trust; rm -rf "$W"' EXIT
[ -x "$NAAB" ] || { echo "naab-lang not built at $NAAB"; exit 1; }
[ -x "$GOV" ] || { echo "naab-gov not built at $GOV"; exit 1; }

echo "=== WS5: A387 sanitization, refusal accuracy, deleted CWD, honest inspect ==="

mkdir -p "$W/proj" "$W/outside"
cat > "$W/proj/govern.json" <<'JSON'
{
  "version": "5.0",
  "mode": "enforce",
  "security": {"sandbox_level": "standard"},
  "capabilities": {
    "filesystem": {"mode": "read", "allowed_paths": ["."]}
  }
}
JSON

# WS5-00: file.list_dir refusal names file.list_dir and ./file.txt (not file.read / .file.txt)
cat > "$W/proj/listdir.naab" <<'NAAB'
use file
main {
  let xs = file.list_dir("./outside_link")
  print(len(xs))
}
NAAB
ln -s "$W/outside" "$W/proj/outside_link"
out0="$(cd "$W/proj" && timeout 30 "$NAAB" run listdir.naab 2>&1)"; rc0=$?
if [ "$rc0" = "3" ] && grep -qF 'file.list_dir("./outside_link"' <<<"$out0" && \
   grep -qF 'file.list_dir("./file.txt"' <<<"$out0" && ! grep -qF '".file.txt"' <<<"$out0"; then
    pass WS5-00 "control & Finding 11: file.list_dir refusal prints file.list_dir and ./file.txt"
else
    fail WS5-00 "file.list_dir refusal inaccurate (rc=$rc0)" "$out0"
fi

# WS5-01: A387 — ANSI ESC, OSC 52 + BEL, UTF-8 C1 (0xC2 0x9B) in refused symlink filename
python3 - "$W/proj" "$W/outside" <<'PY'
import os, sys
proj, out = sys.argv[1], sys.argv[2]
evil = "link_\x1b]52;c;eA==\x07_\x1b[2J_\u009bend"
os.symlink(out, os.path.join(proj, evil))
with open(os.path.join(proj, "a387.naab"), "w", encoding="utf-8") as f:
    f.write('use file\nmain {\n  let x = file.list_dir("./' + evil + '")\n  print(len(x))\n}\n')
PY
cd "$W/proj" && timeout 30 "$NAAB" run a387.naab >"$W/a387.all" 2>&1; rc1=$?
has_ctrl=$(python3 - "$W/a387.all" <<'PY'
import sys
b = open(sys.argv[1], "rb").read()
bad = (b"\x1b" in b) or (b"\x07" in b) or (b"\xc2\x9b" in b)
print("BAD" if bad else "CLEAN")
PY
)
if [ "$rc1" = "3" ] && [ "$has_ctrl" = "CLEAN" ] && grep -qF "link_?]52;c;eA==?_" "$W/a387.all"; then
    pass WS5-01 "A387: ANSI ESC, OSC 52, BEL, and UTF-8 C1 stripped from refusal output"
else
    fail WS5-01 "A387 raw terminal codes leaked (rc=$rc1, ctrl=$has_ctrl)" "$(cat -v "$W/a387.all")"
fi

# WS5-02: Unicode BiDi (U+202E, U+2066) and embedded newline in refused filename
python3 - "$W/proj" "$W/outside" <<'PY'
import os, sys
proj, out = sys.argv[1], sys.argv[2]
bidi = "bad_\u202e\u2066name\nSPOOFED_LINE"
os.symlink(out, os.path.join(proj, bidi))
with open(os.path.join(proj, "bidi.naab"), "w", encoding="utf-8") as f:
    f.write('use file\nmain {\n  let x = file.list_dir("./bad_\u202e\u2066name\\nSPOOFED_LINE")\n  print(len(x))\n}\n')
PY
cd "$W/proj" && timeout 30 "$NAAB" run bidi.naab >"$W/bidi.all" 2>&1; rc2=$?
bidi_check=$(python3 - "$W/bidi.all" <<'PY'
import sys
b = open(sys.argv[1], "rb").read()
has_bidi = (b"\xe2\x80\xae" in b) or (b"\xe2\x81\xa6" in b)
text = b.decode("utf-8", "replace")
spoof_line = any(line.startswith("SPOOFED_LINE") for line in text.splitlines())
has_sanitized = "bad_??name?SPOOFED_LINE" in text
print("CLEAN" if (not has_bidi and not spoof_line and has_sanitized) else f"BAD(bidi={has_bidi},spoof={spoof_line},san={has_sanitized})")
PY
)
if [ "$rc2" = "3" ] && [ "$bidi_check" = "CLEAN" ]; then
    pass WS5-02 "Unicode BiDi overrides and embedded filename newline sanitized in refusal"
else
    fail WS5-02 "BiDi or spoofed line leaked (rc=$rc2, check=$bidi_check)" "$(cat -v "$W/bidi.all")"
fi

# Build two test apps for WS5-03 and WS5-05
mkdir -p "$W/app_def" "$W/app_strict"
cat > "$W/app_def/govern.json" <<'JSON'
{
  "version": "5.0",
  "mode": "enforce",
  "security": {"sandbox_level": "standard"},
  "capabilities": {
    "filesystem": {"mode": "read", "allowed_paths": ["."]},
    "network": {"enabled": false}
  },
  "agents": {
    "qa": {"provider": "gemini", "model": "gemini-2.5-flash", "api_key_env": "GEMINI_API_KEY"}
  }
}
JSON
cat > "$W/app_def/main.naab" <<'NAAB'
main { print("APP_OK") }
NAAB
"$NAAB" build "$W/app_def/main.naab" -o "$W/app_def_bin" >"$W/b1.log" 2>&1
b1_rc=$?

cat > "$W/app_strict/govern.json" <<'JSON'
{
  "version": "5.0",
  "mode": "enforce",
  "security": {"sandbox_level": "standard"},
  "capabilities": {
    "filesystem": {"mode": "read", "allowed_paths": ["."], "reject_hardlinks": true},
    "network": {"enabled": false, "ignore_operator_proxy": true}
  },
  "agents": {
    "qa": {"provider": "gemini", "model": "gemini-2.5-flash", "api_key_env": "GEMINI_API_KEY"}
  }
}
JSON
cp "$W/app_def/main.naab" "$W/app_strict/main.naab"
"$NAAB" build "$W/app_strict/main.naab" -o "$W/app_strict_bin" >"$W/b2.log" 2>&1
b2_rc=$?

# WS5-03: Deleted CWD on bundled app
mkdir -p "$W/gone_app"
out3="$(cd "$W/gone_app" && rmdir "$W/gone_app" && timeout 30 "$W/app_def_bin" 2>&1)"; rc3=$?
if [ "$rc3" = "4" ] && grep -qi "current working directory is unavailable" <<<"$out3" && \
   ! grep -qi "govern.json was found" <<<"$out3"; then
    pass WS5-03 "deleted CWD on bundled app exits 4 with accurate message (not 'govern.json was found')"
else
    fail WS5-03 "deleted CWD on bundled app inaccurate (rc=$rc3)" "$out3"
fi

# WS5-04: Deleted CWD on naab-lang run and naab-gov lint
mkdir -p "$W/gone_cli" "$W/gone_gov"
out4a="$(cd "$W/gone_cli" && rmdir "$W/gone_cli" && timeout 30 "$NAAB" run "$W/app_def/main.naab" 2>&1)"; rc4a=$?
out4b="$(cd "$W/gone_gov" && rmdir "$W/gone_gov" && timeout 30 "$GOV" lint "$W/app_def/main.naab" 2>&1)"; rc4b=$?
if [ "$rc4a" = "4" ] && grep -qi "current working directory is unavailable" <<<"$out4a" && ! grep -qi "govern.json was found" <<<"$out4a" && \
   [ "$rc4b" = "4" ] && grep -qi "current working directory is unavailable" <<<"$out4b" && ! grep -qi "govern.json was found" <<<"$out4b"; then
    pass WS5-04 "deleted CWD on naab-lang run and naab-gov lint exits 4 with accurate message"
else
    fail WS5-04 "deleted CWD CLI failed (run rc=$rc4a, lint rc=$rc4b)" "$out4a"$'\n'"---"$'\n'"$out4b"
fi

# WS5-05: Honest NAAB_APP_INSPECT=1 / naab-lang inspect disclosures (D2, D3, D4)
if [ "$b1_rc" != "0" ] || [ "$b2_rc" != "0" ]; then
    fail WS5-05 "app build failed (b1=$b1_rc b2=$b2_rc)" "$(cat "$W/b1.log" "$W/b2.log")"
else
    ins_def="$(NAAB_APP_INSPECT=1 "$W/app_def_bin" 2>&1)"; rc5a=$?
    ins_strict="$(NAAB_APP_INSPECT=1 "$W/app_strict_bin" 2>&1)"; rc5b=$?
    ascii_ok=$(python3 - <<'PY' "$ins_def" "$ins_strict"
import sys
for s in sys.argv[1:]:
    for ch in s:
        o = ord(ch)
        if not (o == 10 or (0x20 <= o <= 0x7e)):
            print("NON_ASCII")
            sys.exit(0)
print("ASCII_OK")
PY
)
    bad5=""
    [ "$rc5a" = "5" ] || bad5="$bad5 def-rc=$rc5a"
    [ "$rc5b" = "5" ] || bad5="$bad5 strict-rc=$rc5b"
    [ "$ascii_ok" = "ASCII_OK" ] || bad5="$bad5 non-ascii"
    grep -qF "honors launch-time proxy/CA" <<<"$ins_def" || bad5="$bad5 def-missing-proxy"
    grep -qF "hard links follow OS permissions" <<<"$ins_def" || bad5="$bad5 def-missing-hl"
    grep -qF "env var only; ignores ~/.naab/keys" <<<"$ins_def" || bad5="$bad5 def-missing-keys"
    grep -qF "ignores launch-time proxy/CA" <<<"$ins_strict" || bad5="$bad5 strict-missing-proxy"
    grep -qF "rejects hard links" <<<"$ins_strict" || bad5="$bad5 strict-missing-hl"
    grep -qF "env var only; ignores ~/.naab/keys" <<<"$ins_strict" || bad5="$bad5 strict-missing-keys"
    if [ -z "$bad5" ]; then
        pass WS5-05 "NAAB_APP_INSPECT=1 honestly discloses D2, D3, D4 in pure ASCII for default & strict apps"
    else
        fail WS5-05 "inspect disclosure missing:$bad5" "$ins_def"$'\n'"---"$'\n'"$ins_strict"
    fi
fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
