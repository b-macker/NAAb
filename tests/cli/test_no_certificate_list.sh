#!/usr/bin/env bash
# ============================================================
# test_no_certificate_list.sh -- NAAb finds the system's list of certificate
# authorities, and says so when a machine has none (A383)
#
# THE FAILURE THIS CATCHES
#
# Each Linux system keeps that list in a place of its own, and a libcurl is built
# with one of them. A NAAb that carries its own libcurl knew none, so on every
# system but its builder's each HTTPS address failed. A machine without a list,
# a bare container for one, failed with libcurl's words alone: "SSL peer
# certificate or SSH remote key was not OK", or a problem with a path.
#
# An agent whose provider is an HTTPS server of this suite's own, in a mount
# namespace where the system's lists are hidden and one can be put back.
#
#   CL-00  CONTROL: a list that holds the server's authority, named by
#          SSL_CERT_FILE: the agent answers
#   CL-01  no list anywhere: the message says what to install
#   CL-02  CONTROL for CL-01: a list that lacks the authority: the certificate is
#          refused, and nothing is said about a missing list
#   CL-03  the list where Fedora keeps it, and where openSUSE does: found
#   CL-04  SSL_CERT_FILE names a file that is not there: refused as before, and
#          not replaced by the system's list
#
# Kill table (mutants of curl_egress.cpp, by hand):
#   the system's list is not looked for              CL-03 CL-04
#   nothing is said when there is none               CL-01
#   it is said of any refused certificate            CL-02
#   the operator's missing list is replaced          CL-04
# ============================================================
set -uo pipefail
SELF="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }

if [ "${1:-}" = --in-namespace ]; then
    W="$2"; cd "$W/p" || exit 1
    ask() { OUT="$(env -u SSL_CERT_FILE -u CURL_CA_BUNDLE "$@" timeout 60 "$NAAB" run ask.naab 2>&1)"; }
    said() { grep -q 'install its ca-certificates package' <<<"$OUT"; }
    # A private copy of /etc without any list: nothing here reaches the machine's.
    mount --bind "$W/etc" /etc || exit 1
    ask SSL_CERT_FILE="$W/ca.crt"
    if grep -q 'ANSWERED fine' <<<"$OUT"; then pass CL-00 "control: with the authority's list the agent answers"
    else fail CL-00 "the server or the harness does not work" "$OUT"; fi
    ask
    if said && ! grep -q ANSWERED <<<"$OUT"; then pass CL-01 "with no list on the machine it says what to install"
    else fail CL-01 "with no list" "$OUT"; fi
    mkdir -p /etc/ssl/certs; cp "$W/other.crt" /etc/ssl/certs/ca-certificates.crt
    ask
    if ! said && ! grep -q ANSWERED <<<"$OUT" && grep -qi 'certificate' <<<"$OUT"; then pass CL-02 "control: a list without the authority: refused, and no list is said to be missing"
    else fail CL-02 "a list without the authority" "$OUT"; fi
    rm -r /etc/ssl/certs; bad=""
    for place in /etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem /etc/ssl/ca-bundle.pem; do
        mkdir -p "$(dirname "$place")"; cp "$W/ca.crt" "$place"
        ask
        grep -q 'ANSWERED fine' <<<"$OUT" || bad+=" $place"
        if [ -z "$bad" ]; then ask SSL_CERT_FILE=/not/there; grep -q ANSWERED <<<"$OUT" && REPLACED=yes; fi
        rm "$place"
    done
    if [ -z "$bad" ]; then pass CL-03 "the list is found where Fedora keeps it and where openSUSE does"
    else fail CL-03 "not found at:$bad" "$OUT"; fi
    if [ -z "$bad" ] && [ -z "${REPLACED:-}" ]; then pass CL-04 "a file SSL_CERT_FILE names and that is missing is not replaced by the system's list"
    else fail CL-04 "the operator's list was replaced, or CL-03 failed" "$OUT"; fi
    echo "=== Results: $PASS passed, $FAIL failed ==="
    [ "$FAIL" = 0 ]; exit
fi

echo "=== the system's list of certificate authorities ==="
unm() { echo "  SKIP [CL] UNMEASURABLE: $1"; echo "=== Results: 0 passed, 0 failed, 1 skipped ==="; exit 0; }
[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }
[ "$(uname -s)" = Linux ] || unm "the places are Linux systems' own"
command -v python3 >/dev/null && command -v openssl >/dev/null || unm "python3 and openssl make the server"
NS=(unshare -m); [ "$(id -u)" = 0 ] || NS=(unshare -rm)
"${NS[@]}" mount --bind /tmp /tmp 2>/dev/null || unm "no mount namespace here (${NS[*]})"
source "$REPO/tests/helpers/trust_setup.sh"; isolate_trust_store
W="$(mktemp -d "${TMPDIR:-/tmp}/naab-calist-XXXXXX")"
trap 'kill "${SERVER:-0}" 2>/dev/null; rm -rf "${W:?}"' EXIT
mkdir "$W/p" "$W/home" "$W/etc"; cp -a /etc/. "$W/etc/" 2>/dev/null   # what it may not read it does not need
rm -rf "${W:?}/etc/ssl" "${W:?}/etc/pki"
export HOME="$W/home" CL_KEY=stub-key NAAB
unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY all_proxy ALL_PROXY
printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=127.0.0.1\n[v3]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:TRUE\n' > "$W/c.cnf"
for n in ca other; do openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/$n.key" -out "$W/$n.crt" -days 2 -config "$W/c.cnf" 2>/dev/null; done
[ -s "$W/ca.crt" ] || unm "openssl made no certificate"
cat > "$W/server.py" <<'PY'
import http.server, json, ssl, sys
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length") or 0))
        body = json.dumps({"candidates": [{"content": {"parts": [{"text": "fine"}], "role": "model"}, "finishReason": "STOP"}],
                           "usageMetadata": {"promptTokenCount": 1, "candidatesTokenCount": 1}}).encode()
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
class S(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address): pass   # a refused handshake is what most arms want
s = S(("127.0.0.1", 0), H)
c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(sys.argv[1] + "/ca.crt", sys.argv[1] + "/ca.key")
s.socket = c.wrap_socket(s.socket, server_side=True, do_handshake_on_connect=False)
open(sys.argv[1] + "/port", "w").write(str(s.server_address[1]))
s.serve_forever()
PY
python3 "$W/server.py" "$W" & SERVER=$!
for _ in $(seq 100); do [ -s "$W/port" ] && break; sleep 0.1; done
[ -s "$W/port" ] || { echo "  FAIL [CL-00] the server did not start"; exit 1; }
printf '{"version":"5.0","mode":"enforce","agents":{"a":{"provider":"gemini","model":"m","api_key_env":"CL_KEY","api_base":"https://127.0.0.1:%s"}}}\n' "$(cat "$W/port")" > "$W/p/govern.json"
printf 'use agent\nmain {\n    let r = agent.send(agent.create("a"), "hello")\n    print("ANSWERED " + r.get("content"))\n}\n' > "$W/p/ask.naab"
"${NS[@]}" bash "$SELF" --in-namespace "$W"
