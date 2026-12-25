#!/usr/bin/env bash
# Builds and packs a Linux or macOS download: build/NAME.tar.gz with naab-lang
# and naab-gov, and its checksum. release.yml and ci.yml both call it, so the
# file CI checks is made the way the released one is.
#
#   package_unix.sh NAME        e.g. naab-linux-x86_64
#
# No Python is needed or used: NAAb loads the user's when it runs (A364). On
# macOS OpenSSL goes into the binary, because a Mac has none of its own and the
# build machine's path (Homebrew's) is not on every Mac.
set -euo pipefail
name="$1"
flags=()
if [ "$(uname -s)" = Darwin ]; then
    flags=(-DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" -DOPENSSL_USE_STATIC_LIBS=TRUE)
fi
cmake -B build -DCMAKE_BUILD_TYPE=Release -G Ninja ${flags[@]+"${flags[@]}"}
ninja -C build naab-lang naab-gov
strip build/naab-lang build/naab-gov
cd build
tar czf "$name.tar.gz" naab-lang naab-gov
if command -v sha256sum >/dev/null; then sha256sum "$name.tar.gz"; else shasum -a 256 "$name.tar.gz"; fi \
    > "$name.tar.gz.sha256"
cat "$name.tar.gz.sha256"
