#!/usr/bin/env bash
# Checks that a Linux or macOS release archive starts on a machine that has only
# what INSTALL.md tells its reader to install (A364). 2.0.3's needed the exact
# libpython of the machine that built them and stopped before main elsewhere.
#
#   check_unix_archive.sh ARCHIVE.tar.gz               both checks
#   check_unix_archive.sh --libraries ARCHIVE.tar.gz   the first only
#
# 1. The libraries each program names are ones INSTALL.md covers (ALLOWED).
# 2. Linux only: in a clean container (IMAGE, default ubuntu:24.04), without
#    Python, each program starts once INSTALL.md's own apt-get line has run.
#    CONTROL: before that line naab-lang must stop with a missing library, or
#    the container is not clean and the check proves nothing.
# macOS has no container here: its runner has Homebrew's Python, so a start
# there would not show the fault, and check 1 stands alone.
set -euo pipefail
LIBS_ONLY=0
if [ "${1:-}" = "--libraries" ]; then LIBS_ONLY=1; shift; fi
ARCHIVE=${1:?usage: check_unix_archive.sh [--libraries] ARCHIVE.tar.gz}
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE=${IMAGE:-ubuntu:24.04}
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
tar xzf "$ARCHIVE" -C "$D"

if [ "$(uname -s)" = Darwin ]; then
    ALLOWED='^(/usr/lib/|/System/|/opt/homebrew/opt/openssl@3/lib/lib(ssl|crypto)\.3\.dylib$)'
    needs() { otool -L "$1" | tail -n +2 | awk '{print $1}'; }
else
    ALLOWED='^(lib(c|m|gcc_s|stdc\+\+|ffi|sqlite3|curl|ssl|crypto)\.so\.[0-9]+|ld-linux-[a-z0-9_-]+\.so\.[0-9]+)$'
    needs() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
fi

failed=0
for exe in naab-lang naab-gov; do
    libs=$(needs "$D/$exe")
    if [ -z "$libs" ]; then echo "FAILED: no libraries read from $exe -- not a check"; failed=1; continue; fi
    extra=$(grep -Ev "$ALLOWED" <<<"$libs" || true)
    if [ -z "$extra" ]; then echo "ok: $exe names only libraries INSTALL.md covers"
    else echo "FAILED: $exe needs a library INSTALL.md does not name:"; echo "$extra"; failed=1; fi
done
[ "$failed" -eq 0 ] || exit 1
if [ "$LIBS_ONLY" -eq 1 ] || [ "$(uname -s)" = Darwin ]; then exit 0; fi

INSTALL_LINE=$(grep -E '^sudo apt-get install -y lib' "$ROOT/INSTALL.md" | sed 's/^sudo //')
if [ "$(grep -c . <<<"$INSTALL_LINE")" -ne 1 ]; then
    echo "FAILED: INSTALL.md does not have one 'sudo apt-get install -y lib...' line for the archives"; exit 1
fi
printf 'main { print("ARCHIVE_" + "OK") }\n' > "$D/hello.naab"
cat > "$D/inside.sh" <<'EOF'
set -u
cd /archive
if command -v python3 >/dev/null; then echo "FAILED: this image has Python, so it cannot show the fault"; exit 1; fi
out=$(./naab-lang --version 2>&1); rc=$?
if [ "$rc" -eq 127 ] && case "$out" in *"error while loading shared libraries"*) true ;; *) false ;; esac; then
    echo "CONTROL ok: before INSTALL.md's packages naab-lang does not start"
else echo "CONTROL FAILED: naab-lang exited $rc on a bare image: $out"; exit 1; fi
{ apt-get update && DEBIAN_FRONTEND=noninteractive sh -c "$1"; } > /tmp/apt.log 2>&1 || { echo "FAILED: $1"; tail -5 /tmp/apt.log; exit 1; }
bad=0
want() { # want TEXT COMMAND...
    text=$1; shift; out=$("$@" 2>&1); rc=$?
    case "$rc:$out" in 0:*"$text"*) echo "ok: $*" ;; *) echo "FAILED: $* exited $rc: $out"; bad=1 ;; esac
}
want "naab-lang " ./naab-lang --version
want "" ./naab-gov --version
want "ARCHIVE_OK" ./naab-lang --no-governance hello.naab
exit $bad
EOF
# The container reads the archive's files and writes none; proxy settings pass
# through for a machine that reaches its package mirror that way.
docker run --rm -v "$D:/archive:ro" -e http_proxy -e https_proxy "$IMAGE" bash /archive/inside.sh "$INSTALL_LINE"
