#!/usr/bin/env bash
# Checks a macOS download on the machine that built it, which has Homebrew's
# libraries where a user's Mac may have none:
#   1. each binary names only libraries macOS itself has. v2.0.3's named
#      Homebrew's Python and OpenSSL by path, so it started on no other Mac
#      without exactly those installed (A364);
#   2. it is for the macOS version INSTALL.md promises;
#   3. it runs, with Python inside NAAb (Homebrew's python3) and through the
#      python3 macOS puts in /usr/bin, whose version its name does not give;
#   4. the app made with it: Apple's own tool finds its signature whole, and says
#      so of no copy with one byte changed; then check_app.sh. Whether an ordinary
#      Mac opens one from the web cannot be asked here: GitHub's start programs
#      with no signature at all (observed 2026-12-26).
#
#   check_macos_download.sh FILE.tar.gz APP
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
file="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
app="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
dir="$(mktemp -d)"; trap 'rm -rf "$dir"' EXIT
tar xzf "$file" -C "$dir"
failed=0
for b in naab-lang naab-gov; do
    libs="$(otool -L "$dir/$b" | tail -n +2 | awk '{print $1}')"
    [ -n "$libs" ] || { echo "FAILED: otool lists no libraries for $b"; exit 1; }
    other="$(grep -vE '^(/usr/lib/|/System/Library/)' <<<"$libs" || true)"
    if [ -z "$other" ]; then echo "ok: $b names only macOS's own libraries ($(wc -l <<<"$libs" | tr -d ' '))"
    else echo "FAILED: $b needs libraries a Mac may not have:"; sed 's/^/    /' <<<"$other"; failed=1; fi
done
promised="$(sed -n 's/^The macOS download needs macOS \([0-9]*\) or newer.*/\1/p' "$here/../../INSTALL.md")"
built_for="$(otool -l "$dir/naab-lang" | awk '$1 == "minos" { print $2; exit }')"
if [ -n "$promised" ] && [ "${built_for%%.*}" = "$promised" ]; then echo "ok: built for macOS $built_for, as INSTALL.md says"
else echo "FAILED: built for macOS ${built_for:-?}, INSTALL.md says ${promised:-nothing}"; failed=1; fi
brew_python="$(brew --prefix)/bin"
if [ -x "$brew_python/python3" ]; then
    echo "-- Homebrew's python3"
    PATH="$brew_python:$PATH" sh "$here/check_unix_download.sh" "$file" inside || failed=1
else
    echo "UNMEASURABLE: no Homebrew python3 here, so Python inside NAAb was not tried"
fi
echo "-- macOS's own python3"
PATH=/usr/bin:/bin:/usr/sbin:/sbin sh "$here/check_unix_download.sh" "$file" python3 || failed=1
echo "-- $(basename "$app")"
if codesign --verify --strict "$app"; then echo "ok: its signature fits it, says codesign"; else echo "FAILED: codesign finds fault with it"; failed=1; fi
cp "$app" "$dir/changed"
printf changed! | dd of="$dir/changed" bs=1 seek=$(( $(stat -f %z "$app") / 2 )) conv=notrunc 2>/dev/null
if codesign --verify --strict "$dir/changed" 2>/dev/null; then echo "CONTROL FAILED: nor with a copy that has another byte in it"; failed=1
else echo "CONTROL ok: it does with a copy that has another byte in it"; fi
sh "$here/check_app.sh" "$app" || failed=1
exit $failed
