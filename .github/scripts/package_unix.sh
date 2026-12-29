#!/usr/bin/env bash
# Builds and packs a Linux or macOS download: build/NAME.tar.gz with naab-lang,
# naab-gov and naab-licenses.txt, and its checksum. release.yml and ci.yml both
# call it, so the file CI checks is made the way the released one is.
#
#   package_unix.sh NAME [APP]        e.g. naab-linux-x86_64
#
# With APP, also codebase_qa as a one-file app of that name, for a Mac: there the
# download needs nothing but macOS, so an app made with it does not either. The
# Linux one is package_portable.sh's.
#
# No Python is needed or used: NAAb loads the user's when it runs (A364). On
# macOS OpenSSL goes into the binary, because a Mac has none of its own and the
# build machine's path (Homebrew's) is not on every Mac.
set -euo pipefail
name="$1"; app="${2:-}"
flags=()
also=()     # what this download carries besides, for its licence texts (A368)
if [ "$(uname -s)" = Darwin ]; then
    openssl="$(brew --prefix openssl@3)"
    flags=(-DOPENSSL_ROOT_DIR="$openssl" -DOPENSSL_USE_STATIC_LIBS=TRUE)
    also=(--also "OpenSSL=$openssl/LICENSE.txt")
fi
cmake -B build -DCMAKE_BUILD_TYPE=Release -G Ninja ${flags[@]+"${flags[@]}"}
ninja -C build naab-lang naab-gov
strip build/naab-lang build/naab-gov
# Not named LICENSE: a user who unpacks this in a project would lose their own.
python3 .github/scripts/licenses.py build/naab-licenses.txt ${also[@]+"${also[@]}"}
cd build
tar czf "$name.tar.gz" naab-lang naab-gov naab-licenses.txt
[ -z "$app" ] || ./naab-lang build ../examples/codebase_qa/codebase_qa.naab -o "$app"
for file in "$name.tar.gz" ${app:+"$app"}; do
    if command -v sha256sum >/dev/null; then sha256sum "$file"; else shasum -a 256 "$file"; fi | tee "$file.sha256"
done
