#!/usr/bin/env bash
# Builds and packs the Linux download that needs nothing installed, and the app
# made with it, into build/: NAME.tar.gz (naab-lang, naab-gov and
# naab-licenses.txt), the one-file app APP, and a checksum of each. release.yml
# and ci.yml both call it, so the files CI checks are made the way the released
# ones are.
#
#   package_portable.sh NAME APP     e.g. naab-linux-x86_64-portable codebase_qa-linux-x86_64
#
# The build runs in a container (build_portable.sh says why); this needs docker.
# NAAB_DOCKER_ARGS: more `docker run` arguments, for a network behind a proxy.
set -euo pipefail
name="$1"; app="$2"
mkdir -p build/portable
# shellcheck disable=SC2086  # the extra arguments are words
docker run --rm ${NAAB_DOCKER_ARGS:-} -v "$PWD:/src:ro" -v "$PWD/build/portable:/out" \
    ubuntu:22.04 bash /src/.github/scripts/build_portable.sh /src /out
cd build
tar czf "$name.tar.gz" -C portable naab-lang naab-gov naab-licenses.txt
portable/naab-lang build ../examples/codebase_qa/codebase_qa.naab -o "$app"
for file in "$name.tar.gz" "$app"; do sha256sum "$file" | tee "$file.sha256"; done
