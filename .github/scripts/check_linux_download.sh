#!/usr/bin/env bash
# Runs a Linux download on clean machines (containers with nothing but the
# system), installing only the packages INSTALL.md tells the user to install.
#
#   check_linux_download.sh FILE [IMAGE...]
#
# On each machine, in order:
#   1. CONTROL: before those packages it must not start, naming a library it
#      lacks. A machine where it starts anyway proves nothing about the list.
#   2. with them, no python3 at all
#   3. with python3 alone: Debian and Ubuntu leave its shared library out
#   4. with the shared library package INSTALL.md names
#
# NAAB_DOCKER_ARGS: more `docker run` arguments, for a network behind a proxy.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
file="$1"; shift
images=("$@"); [ $# -gt 0 ] || images=(ubuntu:24.04 debian:13)
# The one list: the apt-get line between INSTALL.md's two markers.
packages="$(sed -n '/<!-- download-packages -->/,/<!-- end -->/ s/^sudo apt-get install \(.*\)$/\1/p' "$here/../../INSTALL.md")"
[ -n "$packages" ] || { echo "INSTALL.md names no packages for the downloads"; exit 1; }
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cp "$file" "$work/$(basename "$file")"
cp "$here/check_unix_download.sh" "$work/"
cat > "$work/machine.sh" <<'IN'
#!/bin/sh
# In the container: machine.sh FILE PACKAGES...
set -u
file="$1"; shift
export DEBIAN_FRONTEND=noninteractive
quiet() { "$@" > /tmp/log 2>&1 || { tail -20 /tmp/log; echo "FAILED: $*"; exit 1; }; }
mkdir /tmp/first
case "$file" in *.tar.gz) tar xzf "$file" -C /tmp/first ;; *) cp "$file" /tmp/first/naab-lang; chmod +x /tmp/first/naab-lang ;; esac
if out="$(/tmp/first/naab-lang version 2>&1)"; then echo "CONTROL FAILED: it starts before the packages are installed"; exit 1; fi
case "$out" in
    *"cannot open shared object file"*) echo "CONTROL ok: $(echo "$out" | sed 's/^.*loading shared libraries: //' | head -1)" ;;
    *) echo "CONTROL FAILED: it does not start, for another reason: $out"; exit 1 ;;
esac
failed=0
quiet apt-get update
quiet apt-get install -y --no-install-recommends "$@"
echo "-- $* installed, no python3"
sh /w/check_unix_download.sh "$file" none || failed=1
quiet apt-get install -y --no-install-recommends python3
echo "-- $(python3 --version), without its shared library"
sh /w/check_unix_download.sh "$file" python3 || failed=1
v="$(python3 -c 'import sys; print("%d.%d" % sys.version_info[:2])')"
quiet apt-get install -y --no-install-recommends "libpython$v"
echo "-- $(python3 --version), libpython$v installed"
sh /w/check_unix_download.sh "$file" inside || failed=1
exit $failed
IN
failed=0
for image in "${images[@]}"; do
    echo "=== $(basename "$file") on $image"
    # shellcheck disable=SC2086  # the package list and the extra arguments are words
    if docker run --rm ${NAAB_DOCKER_ARGS:-} -v "$work:/w:ro" "$image" sh /w/machine.sh "/w/$(basename "$file")" $packages; then
        echo "=== $image: ok"
    else
        echo "=== $image: FAILED"; failed=1
    fi
done
exit $failed
