#!/usr/bin/env bash
# ============================================================
# https_smoke.sh NAAB -- one verified HTTPS request to `naab-lang api`
# (A248(c), Bundle 24 PR 6).
#
# CI's macOS and MSVC jobs checked HTTPS only by the version line ("HTTPS for
# naab-lang api: available"); no request was made on either, so a build whose
# TLS server starts and then fails every handshake read green there.
# tests/api/test_rest_tls.sh is the full suite (Linux and build-windows); this
# is the part those two jobs can run: bash 3.2 (macOS) and Git Bash (Windows),
# no `timeout`, no `script`.
#
#   HS-01  the server, given a self-signed certificate in govern.json, answers
#          /health with 200 to a client that trusts ONLY that certificate
#   HS-02  CONTROL: a client that trusts only ANOTHER certificate fails the
#          handshake against the same server (so HS-01's 200 was a verified
#          TLS connection, not any answer)
#   HS-03  plain HTTP to the HTTPS port gets no HTTP 200
#
# The client is Python's ssl module, given the certificate as TEXT (a native
# Windows python cannot open an MSYS path); the request path crosses without
# its leading slash (MSYS rewrites an argument starting with "/"). Exit 0 only
# when all three hold; 2 when a prerequisite is missing (UNMEASURABLE).
# ============================================================
set -u
NAAB="${1:?usage: https_smoke.sh PATH_TO_NAAB_LANG}"
case "$NAAB" in /*|[A-Za-z]:*) ;; *) NAAB="$(pwd)/$NAAB" ;; esac
[ -x "$NAAB" ] || [ -x "$NAAB.exe" ] || { echo "UNMEASURABLE: naab-lang not found at $NAAB"; exit 2; }
command -v openssl >/dev/null 2>&1 || { echo "UNMEASURABLE: no openssl command"; exit 2; }
PY=""
for c in python3 python; do
    if "$c" -c 'import ssl, http.client' >/dev/null 2>&1; then PY="$c"; break; fi
done
[ -n "$PY" ] || { echo "UNMEASURABLE: no python with ssl"; exit 2; }

W="$(mktemp -d 2>/dev/null || mktemp -d -t naab_https)"
[ -n "$W" ] && [ -d "$W" ] || { echo "UNMEASURABLE: no work directory"; exit 2; }
# An unsigned govern.json is an INTEGRITY BLOCK when any key is trusted: point
# the trust store at a directory that does not exist, which reads as empty (as
# tests/helpers/trust_setup.sh's isolate_trust_store does).
export NAAB_TRUST_STORE_DIR="$W/no-trust-store"
PID=""
# Under Git Bash the server is a native process: MSYS's kill may not reach it,
# so it is also stopped by its Windows process id where MSYS records one.
cleanup() {
    if [ -n "$PID" ]; then
        if [ -r "/proc/$PID/winpid" ] && command -v taskkill >/dev/null 2>&1; then
            taskkill //F //PID "$(cat "/proc/$PID/winpid")" >/dev/null 2>&1
        fi
        kill "$PID" 2>/dev/null
    fi
    rm -rf "${W:?}"
}
trap cleanup EXIT
cd "$W" || exit 2

cat > client.py <<'PYEOF'
import http.client, os, ssl, sys
mode, port, path = sys.argv[1], int(sys.argv[2]), "/" + sys.argv[3]
try:
    if mode == "https":
        ctx = ssl.create_default_context(cadata=os.environ["HS_CA_PEM"])
        conn = http.client.HTTPSConnection("127.0.0.1", port, timeout=3, context=ctx)
    else:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    conn.request("GET", path)
    sys.stdout.write("STATUS %d\n" % conn.getresponse().status)
except Exception as e:
    sys.stdout.write("ERROR %s\n" % type(e).__name__)
PYEOF
client() { "$PY" client.py "$@" | tr -d '\r'; }

# A config file, not -subj/-addext: no argument starts with "/", and LibreSSL
# (macOS's openssl) reads it too.
mkcert() {
    printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=127.0.0.1\n[v3]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n' > "$1.cnf"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$1.key" -out "$1.crt" -days 2 -config "$1.cnf" >/dev/null 2>&1
}
mkcert srv && mkcert other || { echo "UNMEASURABLE: openssl could not make a certificate"; exit 2; }
printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},\n "capabilities": {"filesystem": {"mode": "read"}},\n "api": {"key": "k-smoke", "tls_cert": "srv.crt", "tls_key": "srv.key"}}\n' > govern.json

PORT=$((20000 + RANDOM % 9000))
"$NAAB" api "$PORT" > server.log 2>&1 &
PID=$!
export HS_CA_PEM
HS_CA_PEM="$(cat srv.crt)"
R=""; i=0
while [ "$i" -lt 75 ]; do
    R="$(client https "$PORT" health)"
    case "$R" in "STATUS 200"*) break ;; esac
    kill -0 "$PID" 2>/dev/null || break
    sleep 0.2; i=$((i + 1))
done

FAIL=0
if [ "$R" = "STATUS 200" ]; then
    echo "  PASS [HS-01] HTTPS /health answers 200 to a client trusting only the configured certificate"
else
    echo "  FAIL [HS-01] no verified HTTPS answer (last probe: $R)"; FAIL=1
    sed 's/^/       | /' server.log | head -20
fi
# HS-02 and HS-03 are read only against a server HS-01 saw answer: against
# nothing listening every probe fails, which would read as a pass.
if [ "$FAIL" -ne 0 ]; then
    echo "  UNMEASURABLE [HS-02] [HS-03] no server answered"
    exit 1
fi
R2="$(HS_CA_PEM="$(cat other.crt)" client https "$PORT" health)"
case "$R2" in
    "ERROR SSL"*) echo "  PASS [HS-02] CONTROL: a client trusting another certificate fails the handshake ($R2)" ;;
    *) echo "  FAIL [HS-02] CONTROL: a client trusting another certificate did not fail the handshake ($R2)"; FAIL=1 ;;
esac
R3="$(client http "$PORT" health)"
case "$R3" in
    "STATUS 200") echo "  FAIL [HS-03] the HTTPS port answered plain HTTP with 200"; FAIL=1 ;;
    *) echo "  PASS [HS-03] plain HTTP to the HTTPS port gets no 200 ($R3)" ;;
esac
exit "$FAIL"
