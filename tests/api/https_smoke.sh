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
# When HS-01 fails, four DIAGNOSTIC lines say where (they decide no verdict):
# the server's exit status, whether a program runs with no govern.json,
# whether one runs under the same govern.json without its api block, and
# whether the same server answers over plain HTTP. The MSVC job ran nothing
# but `version` before this script, so its first failure (HS-01, an empty
# server log, the server gone within seconds) could not say which of those
# broke.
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
PIDS=""
# Under Git Bash the server is a native process: MSYS's kill may not reach it,
# so it is also stopped by its Windows process id where MSYS records one.
stop_server() {
    if [ -r "/proc/$1/winpid" ] && command -v taskkill >/dev/null 2>&1; then
        taskkill //F //PID "$(cat "/proc/$1/winpid")" >/dev/null 2>&1
    fi
    kill "$1" 2>/dev/null
}
cleanup() {
    for p in $PIDS; do stop_server "$p"; done
    cd / && rm -rf "${W:?}"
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
# Run from $W only: client.py is named relative to it.
client() { "$PY" client.py "$@" | tr -d '\r'; }

# A config file, not -subj/-addext: no argument starts with "/", and LibreSSL
# (macOS's openssl) reads it too.
mkcert() {
    printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=127.0.0.1\n[v3]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n' > "$1.cnf"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$1.key" -out "$1.crt" -days 2 -config "$1.cnf" >/dev/null 2>&1
}
# govern.json for DIR with API_JSON as its api block (none when empty). Each
# server or program has its own directory under $W, which holds none, so a
# program's discovery cannot find another's config. Two plain printf forms, not
# a ${2:+...} expansion carrying quotes (CLAUDE.md: that shape can eat the
# quotes it inserts), and each file is parsed before anything reads it --
# Python reads the BYTES on stdin, so no MSYS path reaches a native python.
config() {
    if [ -n "$2" ]; then
        printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},\n "capabilities": {"filesystem": {"mode": "read"}},\n "api": %s}\n' "$2" > "$1/govern.json"
    else
        printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},\n "capabilities": {"filesystem": {"mode": "read"}}}\n' > "$1/govern.json"
    fi
    "$PY" -c 'import json, sys; json.load(sys.stdin.buffer)' < "$1/govern.json" ||
        { echo "UNMEASURABLE: $1/govern.json is not JSON"; exit 2; }
}

mkdir https http gov plain || exit 2
(cd https && mkcert srv && mkcert other) || { echo "UNMEASURABLE: openssl could not make a certificate"; exit 2; }
config https '{"key": "k-smoke", "tls_cert": "srv.crt", "tls_key": "srv.key"}'
export HS_CA_PEM
HS_CA_PEM="$(cat https/srv.crt)"

# serve DIR SCHEME: start `naab-lang api` in DIR and probe /health over SCHEME
# until it answers 200, the server exits, or 75 probes pass. Sets PORT, R (the
# last probe) and SRV (what became of the server).
serve() {
    PORT=$((20000 + RANDOM % 9000))
    cd "$1" || return
    "$NAAB" api "$PORT" > server.log 2>&1 &
    local pid=$!
    PIDS="$PIDS $pid"
    cd "$W" || return
    R=""; SRV="still running"
    local i=0
    while [ "$i" -lt 75 ]; do
        R="$(client "$2" "$PORT" health)"
        case "$R" in "STATUS 200"*) return ;; esac
        if ! kill -0 "$pid" 2>/dev/null; then
            wait "$pid"
            SRV="exited with status $?"
            return
        fi
        sleep 0.2; i=$((i + 1))
    done
}
# What a command printed, on one line, at most its first 5 lines.
oneline() { printf '%s\n' "$1" | tr -d '\r' | sed -n '1,5p' | tr '\n' ' '; }
diag() { echo "  DIAGNOSTIC $*"; }

serve https https
FAIL=0
if [ "$R" = "STATUS 200" ]; then
    echo "  PASS [HS-01] HTTPS /health answers 200 to a client trusting only the configured certificate"
else
    echo "  FAIL [HS-01] no verified HTTPS answer (last probe: $R)"; FAIL=1
    sed 's/^/       | /' https/server.log
fi
if [ "$FAIL" -ne 0 ]; then
    diag "[HS-D1] the HTTPS server: $SRV; its log holds $(wc -c < https/server.log | tr -d ' ') bytes"
    printf 'main { print("smoke-ran") }\n' > plain/hello.naab
    cp plain/hello.naab gov/hello.naab
    out="$(cd plain && "$NAAB" --no-governance hello.naab 2>&1)"; rc=$?
    diag "[HS-D2] a program with no govern.json: status $rc: $(oneline "$out")"
    config gov ""
    out="$(cd gov && "$NAAB" hello.naab 2>&1)"; rc=$?
    diag "[HS-D3] a program under the same govern.json without its api block: status $rc: $(oneline "$out")"
    config http '{"key": "k-smoke"}'
    serve http http
    diag "[HS-D4] the same server over plain HTTP: $R; the server: $SRV"
    sed 's/^/       | /' http/server.log | sed -n '1,8p'
    # Windows only (Git Bash). The MSVC job's second run read status 127 with
    # no output on D1-D4 while `version` runs from cmd in the step before; Git
    # Bash reports a native process that ends with a Windows exception status
    # (a missing DLL, a fail-fast) as 127. These say which.
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*)
            out="$("$NAAB" version 2>&1)"; rc=$?
            diag "[HS-D5] version, launched from this bash: status $rc: $(oneline "$out")"
            out="$(cd plain && env -u NAAB_TRUST_STORE_DIR -u HS_CA_PEM "$NAAB" --no-governance hello.naab 2>&1)"; rc=$?
            diag "[HS-D6] D2 without this script's two exported variables: status $rc: $(oneline "$out")"
            if command -v powershell.exe >/dev/null 2>&1 && command -v cygpath >/dev/null 2>&1; then
                out="$(HS_EXE="$(cygpath -w "$NAAB")" HS_DIR="$(cygpath -w "$W/plain")" powershell.exe -NoProfile -NonInteractive -Command \
                    'Set-Location $env:HS_DIR; $o = & $env:HS_EXE --no-governance hello.naab 2>&1; "RAW=0x{0:X8}" -f $LASTEXITCODE; $o | Select-Object -First 3' 2>&1)"
                diag "[HS-D7] D2 started by PowerShell, its 32-bit exit code: $(oneline "$out")"
            else
                diag "[HS-D7] no powershell.exe or cygpath"
            fi
            if command -v ldd >/dev/null 2>&1; then
                out="$(ldd "$NAAB" 2>&1)"
                diag "[HS-D8] DLLs resolved outside C:/Windows (ldd):"
                grep -iv '/c/windows/' <<<"$out" | tr -d '\r' | sed 's/^/       | /'
            else
                diag "[HS-D8] no ldd"
            fi
            ;;
    esac
    echo "  UNMEASURABLE [HS-02] [HS-03] no HTTPS server answered"
    exit 1
fi
R2="$(HS_CA_PEM="$(cat https/other.crt)" client https "$PORT" health)"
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
