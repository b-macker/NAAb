#!/usr/bin/env bash
# Runs the Linux download that needs nothing installed, and the app made with
# it, on clean machines: containers with nothing but the system.
#
#   check_portable.sh FILE.tar.gz APP [IMAGE...]
#
# On each machine, in order:
#   1. CONTROL: the machine has no libcurl. Where it has one (Fedora's package
#      manager uses it) a program that still needed it would start too, so at
#      least one machine must have none.
#   2. the download, as check_unix_download.sh runs the other one
#   3. without a certificate list an HTTPS address fails, and the message says
#      what is missing; with the system's package installed it answers
#   4. the app: it shows what is in it; it reads the folder it is started in and
#      none other; a folder that holds a key is refused before anything is sent
#
# NAAB_DOCKER_ARGS: more `docker run` arguments, for a network behind a proxy.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
file="$1"; app="$2"; shift 2
images=("$@"); [ $# -gt 0 ] || images=(ubuntu:22.04 ubuntu:24.04 debian:12 debian:13 fedora:latest)
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cp "$file" "$work/naab.tar.gz"; cp "$app" "$work/app"; cp "$here/check_unix_download.sh" "$work/"
cat > "$work/machine.sh" <<'IN'
#!/bin/sh
set -u
failed=0
expect() {
    what="$1"; status="$2"; text="$3"; shift 3
    out="$("$@" 2>&1)"; got=$?
    if [ "$got" = "$status" ] && printf '%s\n' "$out" | grep -q -- "$text"; then echo "ok: $what"
    else
        echo "FAILED: $what (exit $got, wanted $status and '$text')"
        printf '%s\n' "$out" | head -20 | sed 's/^/    /'
        failed=1
    fi
}
if ldconfig -p | grep -q 'libcurl\.so'; then echo "note: this machine has a libcurl of its own"
else echo "CONTROL ok: this machine has no libcurl"; fi
where=none
if command -v python3 >/dev/null; then where=python3; ldconfig -p | grep -q 'libpython3\.[0-9]*\.so' && where=inside; fi
sh /w/check_unix_download.sh /w/naab.tar.gz "$where" || failed=1

mkdir /tmp/n && tar xzf /w/naab.tar.gz -C /tmp/n
printf '{"version": "5.0", "mode": "audit", "capabilities": {"network": {"enabled": true}}}\n' > /tmp/n/govern.json
printf 'use http\nmain { let r = http.get("https://github.com/robots.txt")\n  print("STATUS_" + string(r.get("status"))) }\n' > /tmp/n/h.naab
fetch="/tmp/n/naab-lang run --allow-network /tmp/n/h.naab"
if [ ! -e /etc/ssl/certs/ca-certificates.crt ] && command -v apt-get >/dev/null; then
    # shellcheck disable=SC2086
    expect "without a certificate list it says what is missing" 1 'install its ca-certificates package' $fetch
    export DEBIAN_FRONTEND=noninteractive
    { apt-get update && apt-get install -y --no-install-recommends ca-certificates; } > /tmp/log 2>&1 || { tail -20 /tmp/log; failed=1; }
fi
# shellcheck disable=SC2086
expect "with one, HTTPS works" 0 '^STATUS_200$' $fetch

cp /w/app /tmp/app && chmod +x /tmp/app
mkdir /tmp/project /tmp/keyed
printf 'def add(a, b): return a + b\n' | tee /tmp/project/main.py > /tmp/keyed/main.py
printf '{"key": "%s%s"}\n' sk-ant-api03- aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa > /tmp/keyed/config.json
cd /tmp/project
expect "the app shows what is in it" 5 'codebase_qa.naab' env NAAB_APP_INSPECT=1 /tmp/app
expect "it carries the licence texts" 5 'licences  *of NAAb' env NAAB_APP_INSPECT=1 /tmp/app
expect "without a key it names the variable" 1 'GEMINI_API_KEY' /tmp/app
export GEMINI_API_KEY=not-a-key
expect "it reads the folder it is started in, and says when no model answers" 1 'Loaded 1 file' /tmp/app
expect "it refuses another folder" 3 'filesystem' /tmp/app /etc
cd /tmp/keyed
expect "a folder with a key in it is refused" 3 'no_secrets' /tmp/app
[ -z "$(ls -A /tmp/project | grep -v '^main.py$')" ] || { echo "FAILED: it left files behind: $(ls -A /tmp/project)"; failed=1; }
exit $failed
IN
failed=0; control=no
for image in "${images[@]}"; do
    echo "=== $(basename "$file") and $(basename "$app") on $image"
    # shellcheck disable=SC2086
    if docker run --rm ${NAAB_DOCKER_ARGS:-} -v "$work:/w:ro" "$image" sh /w/machine.sh </dev/null > "$work/log"; then echo "=== $image: ok" >> "$work/log"
    else echo "=== $image: FAILED" >> "$work/log"; failed=1; fi
    cat "$work/log"
    ! grep -q '^CONTROL ok' "$work/log" || control=yes
done
[ $control = yes ] || { echo "CONTROL FAILED: every machine has a libcurl"; failed=1; }
exit $failed
