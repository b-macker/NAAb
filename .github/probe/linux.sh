#!/usr/bin/env bash
# Probe (not merged). linux.sh BINARY LABEL: the binary with its libraries
# built in, on bare machines, beside the released one.
set -u
bin="$1"; label="$2"; w="$(mktemp -d)"; say() { echo "RESULT linux $label | $1 | $2"; }
cp "$bin" "$w/static"; strip "$w/static"
curl -sSL -o "$w/rel.tgz" https://github.com/b-macker/NAAb/releases/latest/download/naab-linux-x86_64.tar.gz; mkdir "$w/rel"; tar xzf "$w/rel.tgz" -C "$w/rel"; cp "$w/rel/naab-lang" "$w/released"
for f in static released; do say "$f needs" "$(readelf -d "$w/$f" | grep NEEDED | grep -oE '\[[^]]*' | tr -d '[' | tr '\n' ' ')"; say "$f size, newest glibc" "$(stat -c%s "$w/$f") $(readelf -V "$w/$f" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1)"; done
head -c 200000 /dev/urandom > "$w/pay"; cat "$w/static" "$w/pay" > "$w/app"; chmod +x "$w"/*
printf 'main { print("APP_OK") }\n' > "$w/h.naab"
mkdir "$w/net"; echo '{"version":"5.0","mode":"audit","capabilities":{"network":{"enabled":true}}}' > "$w/net/govern.json"
printf 'use http\nmain { let r = http.get("https://api.github.com/zen")\n print("HTTPS_STATUS " + string(r)) }\n' > "$w/net/h.naab"
cat > "$w/in.sh" <<'I'
one() { out="$("$@" 2>&1)"; rc=$?; if printf '%s\n' "$out" | grep -q '^APP_OK$'; then echo runs; else echo "does NOT run (exit $rc: $(printf '%s' "$out" | tr '\n' ' ' | cut -c1-110))"; fi; }
net() { out="$("$@" 2>&1)"; printf '%s\n' "$out" | grep -oE '"?status(_code)?"?: *[0-9]+|[Cc]ertificate[^.]{0,60}|SSL[^.]{0,60}|error[^.]{0,80}' | head -1; }
echo "released: $(one /w/released --no-governance /w/h.naab)"
echo "static: $(one /w/static --no-governance /w/h.naab)"
echo "static with data added: $(one /w/app --no-governance /w/h.naab)"
echo "static https, as is: $(net /w/static run --allow-network /w/net/h.naab)"
if command -v apt-get >/dev/null; then (apt-get update && apt-get install -y --no-install-recommends ca-certificates) >/dev/null 2>&1; echo "static https, with ca-certificates: $(net /w/static run --allow-network /w/net/h.naab)"; fi
I
for image in ubuntu:24.04 ubuntu:22.04 debian:13 debian:12 fedora:latest rockylinux:9 alpine:latest; do
  docker run --rm -v "$w:/w:ro" "$image" sh /w/in.sh 2>&1 | while IFS= read -r l; do say "$image" "$l"; done
done
