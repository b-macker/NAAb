#!/usr/bin/env bash
# ============================================================
# test_download_licenses.sh -- every download carries the licence texts of NAAb
# and of the code built into it (A368)
#
# THE FAILURE THIS CATCHES
#
# The published archives held the programs and no licence text at all
# (observed by listing v2.0.3's). The programs contain Abseil,
# cpp-httplib, fmt, JSON for Modern C++, QuickJS, RE2, spdlog and toml++, the
# macOS ones OpenSSL too, and the Windows zip ships OpenSSL, curl, SQLite and
# zlib as DLLs; each licence asks that its text go with the copies.
#
# .github/scripts/licenses.py writes naab-licenses.txt, and stops the packaging
# on anything in external/ nobody has decided about. This suite runs it, and
# package_unix.sh with stand-ins for cmake, ninja, strip and brew. That the
# finished downloads hold the file is checked where they are made
# (check_unix_download.sh, check_windows_zip.ps1): the packaging jobs of ci.yml
# and release.yml. The single signed naab-lang file on the release page is one
# program and carries no text.
#
#   DL-00  the file holds, word for word, NAAb's LICENSE and the licence of each
#          library below external/ that CMakeLists.txt builds or includes
#   DL-01  something new in external/ stops it, named, and nothing is written;
#          CONTROL: the same tree without it writes the file
#   DL-02  a licence text that is missing or empty stops it
#   DL-03  the Linux archive holds naab-lang, naab-gov and the texts
#   DL-04  the macOS archive holds OpenSSL's text too, and without that text no
#          archive is made
#
# Kill table (each mutant run, 2026-12-26): a library in neither table DL-00
# DL-01 DL-03 DL-04; one moved to "not built in" DL-00; an unknown entry let
# through DL-01; the length not checked DL-02; the file left out of the archive
# DL-03 DL-04; OpenSSL's text not passed DL-04.
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
SCRIPTS="${DL_SCRIPTS:-$REPO/.github/scripts}"
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       -> /'; }

echo "=== every download carries its licence texts (A368) ==="
if ! command -v python3 >/dev/null; then
    fail DL-00 "python3 is needed"; echo "=== Results: $PASS passed, $FAIL failed ==="; exit 1
fi
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-dl-XXXXXX")"; trap 'rm -rf "$W"' EXIT

# A copy of what the scripts read: the licence texts and the entries' names.
T="$W/tree"; mkdir -p "$T/.github/scripts" "$T/external"
cp "$SCRIPTS/licenses.py" "$SCRIPTS/package_unix.sh" "$T/.github/scripts/"
cp "$REPO/LICENSE" "$T/"
(cd "$REPO/external" && for e in *; do
    if [ -d "$e" ]; then mkdir "$T/external/$e"; cp "$e"/LICENSE* "$T/external/$e/" 2>/dev/null
        [ ! -d "$T/external/$e/LICENSES" ] || rm -r "$T/external/$e/LICENSES"
    else : > "$T/external/$e"; fi
done)
gen() { OUT="$(cd "$T" && python3 .github/scripts/licenses.py "$W/$1" "${@:2}" 2>&1)"; RC=$?; }

# What CMake builds or includes, less the unit tests and the separate REPLs.
USED="$(grep -oE 'external/[A-Za-z0-9_.-]+' "$REPO/CMakeLists.txt" | sed 's#external/##' | sort -u | grep -vE '^(googletest|linenoise.*)$')"
gen all.txt
missing="$(python3 - "$W/all.txt" "$REPO" $USED <<'PY'
import glob, os, sys
def text(p):
    return open(p, encoding="utf-8", errors="replace").read().replace("\r\n", "\n").strip()
out, repo, used = sys.argv[1], sys.argv[2], sys.argv[3:]
have = text(out) if os.path.exists(out) else ""
miss = [] if text(repo + "/LICENSE") in have else ["NAAb"]
for d in used:
    files = [f for f in glob.glob(repo + "/external/" + d + "/LICENSE*") if os.path.isfile(f)]
    if not files or not any(text(f) in have for f in files):
        miss.append(d)
sys.stdout.write(" ".join(miss))
PY
)"
n=$(wc -w <<<"$USED" | tr -d ' ')
if [ "$RC" = 0 ] && [ -z "$missing" ] && [ "$n" -ge 8 ]; then pass DL-00 "NAAb's licence and those of the $n libraries CMakeLists.txt uses are there, word for word"
else fail DL-00 "a licence text is missing" "exit $RC, libraries $n, missing: $missing"$'\n'"$OUT"; fi

mkdir "$T/external/newlib"; gen new.txt; a=$RC; msg="$OUT"; rmdir "$T/external/newlib"
gen again.txt
if [ "$a" != 0 ] && [ ! -e "$W/new.txt" ] && grep -q 'external/newlib' <<<"$msg" && [ "$RC" = 0 ] && [ -s "$W/again.txt" ]; then
    pass DL-01 "a new library stops it, named, with nothing written; without it the file is written"
else fail DL-01 "a library nobody decided about" "exit $a ($msg), without it $RC ($OUT)"; fi

mv "$T/external/fmt/LICENSE" "$W/fmt"; gen gone.txt; a=$RC
: > "$T/external/fmt/LICENSE"; gen empty.txt; b=$RC
mv "$W/fmt" "$T/external/fmt/LICENSE"
if [ "$a" != 0 ] && [ "$b" != 0 ] && [ ! -e "$W/gone.txt" ] && [ ! -e "$W/empty.txt" ]; then pass DL-02 "a missing or empty licence text stops it"
else fail DL-02 "a download would be made without a licence text" "missing: exit $a, empty: exit $b"; fi

# package_unix.sh with stand-ins: ninja makes the two programs, uname and brew
# answer as a Mac's when the arm asks.
B="$W/bin"; mkdir "$B" "$W/ssl"
printf '#!/bin/sh\nmkdir -p build\n' > "$B/cmake"; printf '#!/bin/sh\necho x > build/naab-lang; echo x > build/naab-gov\n' > "$B/ninja"
printf '#!/bin/sh\nexit 0\n' > "$B/strip"
printf '#!/bin/sh\necho "${FAKE_OS:-Linux}"\n' > "$B/uname"; printf '#!/bin/sh\necho "%s"\n' "$W/ssl" > "$B/brew"
chmod +x "$B"/*
# pack OS NAME -> RC, HAS: the names in the archive
pack() {
    OUT="$(cd "$T" && FAKE_OS="$1" PATH="$B:$PATH" bash .github/scripts/package_unix.sh "$2" 2>&1)"; RC=$?
    HAS=""; [ ! -s "$T/build/$2.tar.gz" ] || HAS="$(tar tzf "$T/build/$2.tar.gz" | sort | tr '\n' ' ')"
}
WANT="naab-gov naab-lang naab-licenses.txt "
pack Linux lin
if [ "$RC" = 0 ] && [ "$HAS" = "$WANT" ] && grep -qx QuickJS "$T/build/naab-licenses.txt"; then pass DL-03 "the Linux archive: $HAS"
else fail DL-03 "the Linux archive" "exit $RC, holds: $HAS"$'\n'"$(tail -4 <<<"$OUT")"; fi

pack Darwin nossl; a=$RC; none="$HAS"
printf 'OPENSSL-TEXT %0300d\n' 0 > "$W/ssl/LICENSE.txt"
pack Darwin mac
if [ "$a" != 0 ] && [ -z "$none" ] && [ "$RC" = 0 ] && [ "$HAS" = "$WANT" ] && grep -q '^OPENSSL-TEXT' "$T/build/naab-licenses.txt"; then
    pass DL-04 "the macOS archive holds OpenSSL's text too, and is not made without it"
else fail DL-04 "the macOS archive" "without OpenSSL's text: exit $a, holds: $none; with it: exit $RC, holds: $HAS"$'\n'"$(tail -4 <<<"$OUT")"; fi

echo "=== Results: $PASS passed, $FAIL failed ==="
[ "$FAIL" = 0 ]
