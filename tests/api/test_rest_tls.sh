#!/usr/bin/env bash
# ============================================================
# test_rest_tls.sh -- naab-lang api serves HTTPS from govern.json's
# api.tls_cert / api.tls_key (Bundle 19 PR 6, the owner's decision 28), and
# never falls back to plain HTTP. Plus two refusals found while building it:
# a govern.json that does not load no longer starts the server (A235,
# decision 31), and an api value the loader would drop refuses the config
# (A233, decision 32).
#
# Before this, both keys were parsed and read by nothing: the server was a
# plain httplib::Server, so an operator who set a certificate sent every API
# key in plain text (step 3 warned at load instead). The client is Python's
# ssl module trusting ONLY the suite's own self-signed certificate, so a 200
# over https proves the server presented that certificate; the certificate
# reaches the client as text (TLS_CA_PEM), never as a path, because a native
# Windows python cannot open an MSYS path.
#
#   TL-00  CONTROL: no TLS keys -> plain HTTP answers, and the https client
#          fails against it (the client can tell the two apart)
#   TL-00b the plain server says requests and keys travel unencrypted
#   TL-01  both keys -> HTTPS answers, verified against the suite's cert, and
#          the presented certificate is that cert
#   TL-02  plain HTTP to the HTTPS port gets no HTTP response
#   TL-03  the API key still decides over HTTPS (401 without, 200 with)
#   TL-04  relative paths are relative to govern.json, not the server's cwd
#   TL-05a/b one key without the other refuses to start (exit 4)
#   TL-06  a certificate file that does not exist refuses to start
#   TL-07  a key that does not match the certificate refuses to start
#   TL-08  an encrypted key refuses to start; TL-08p under a terminal, where
#          OpenSSL's default callback would prompt (UNMEASURABLE without
#          `script`)
#   TL-09  a certificate file that is not PEM refuses to start
#   TL-10  A235: a govern.json that does not load refuses to start, with and
#          without --no-governance; TL-10c CONTROL: no govern.json at all
#          still starts
#   TL-11  A233: each api value the loader would drop refuses the config;
#          TL-11c CONTROL: the well-typed forms load and a scoped key is
#          refused outside its scope
#   TL-12  an /execute program cannot read the TLS private key; TL-12c
#          CONTROL: it reads the certificate (POSIX: /execute is 501 on Windows)
#   TL-13  setting the TLS keys draws no "is read by nothing" warning;
#          TL-13c CONTROL: a still-warned setting warns in the same run
#   TL-14  `naab-lang version` says HTTPS is available (every arm above that
#          serves HTTPS is UNMEASURABLE when it is not)
#   TL-16  A248(d): a <<sh>> block in an /execute program cannot read the TLS
#          key where Linux Landlock confines the worker's children (Bundle 24
#          PR 3): the key is a protected path, so the child gets no read rule
#          for it. TL-16c CONTROL: the same block reads the certificate.
#          TL-16n PINNED (CONTRA-013): with Landlock removed
#          (tools/oscage/no_landlock.py, the server and its worker under it)
#          the block reads the key -- the limit where Landlock is missing.
#          UNMEASURABLE without Landlock, or where /execute is 501 (Windows)
#   TL-17  A248(a), api.tls_client_ca: a client without a certificate is
#          refused at the handshake; TL-17b one another CA signed is refused;
#          TL-17c CONTROL: one the configured CA signed is served
#   TL-18a/b/c a client CA without HTTPS, a missing one, and one holding no PEM
#          certificate each refuse to start (exit 4)
#   TL-19  an /execute program cannot read the client CA file; TL-19c CONTROL:
#          it reads the certificate
#   TL-20  an extends child keeps its parent's client CA, anchored to the
#          parent's directory; TL-20c CONTROL: the child serves a client with
#          the right certificate
#   TL-15  A248(b): a certificate CHAIN -- a leaf signed by an intermediate
#          signed by a root, the file holding leaf then intermediate -- is
#          served whole: a client trusting ONLY the root verifies it, and the
#          peer is the leaf. TL-15c CONTROL: the leaf alone, same key, is
#          served (a client trusting root and intermediate reaches it) and the
#          root-only client then fails -- so TL-15's 200 needed the
#          intermediate the server sent
#
# KILL TABLE (each mutant run 2026-11-27, one build each; each turned its arms red)
#   K1  makeServer() always builds a plain server          -> TL-01, TL-02, TL-03, TL-04, TL-12
#   K2  main.cpp skips checkTlsFiles() (makeServer() then
#       throws: exit 1, not the refusal)                   -> TL-05a/b, TL-06..TL-09, TL-08p
#   K3  paths resolved against the cwd, not govern.json    -> TL-04
#   K4  the A235 refusal removed                           -> TL-10, TL-11 (a refused config
#       reaches the server only as one that did not load)
#   K5  the api type checks removed                        -> TL-11
#   K6  the TLS key not added to the protected paths       -> TL-12 (and TL-16, re-run 2026-12-07)
#   K7  the two warn-table entries kept                    -> TL-13
#   K8  the no-passphrase callback removed                 -> TL-08p
#   K9  (2026-12-07) SSL_CTX_use_certificate_file, the leaf
#       only, in place of the chain loader                 -> TL-15
#   Client certificates (A248(a), each mutant built alone and the suite run 2026-12-21):
#   T1  the SSL_CTX_set_verify() call removed (no client
#       certificate asked for or verified)                 -> TL-17, TL-17b, TL-20
#   T2  the CA file never loaded into the verify store     -> TL-17, TL-17b, TL-17c (no
#       server starts: it cannot verify any client)
#   T3  a client CA without api.tls_cert/tls_key accepted  -> TL-18a
#   T4  the client CA not a protected path                 -> TL-19
#   T5  an extends child not inheriting the client CA      -> TL-20
#   T6  the api.tls_client_ca type check removed           -> TL-11
#   T7  a parent's client CA not anchored to its directory -> TL-20 (the child refuses to start)
#   T8  the empty-list half of the "no certificate" check
#       removed: survives, and changes nothing -- OpenSSL
#       3.0.13's SSL_load_client_CA_file returns NULL for an
#       empty file, text, a private key alone and a missing
#       file (observed); the half stays as a guard for a
#       library that returns an empty list                 -> none (equivalent here)
#   H1  (harness, 2026-11-28) the request path passed with its slash, as the
#       first version did, under TLS_SIMULATE_WINDOWS=1    -> TL-00..TL-04, TL-10c, TL-11c, TL-12
#       (12 passed, 8 failed: build-windows' result at 769c41e0, reproduced)
#   Not mutated: SSL_CTX_set_min_proto_version (OpenSSL 3's default security
#   level already refuses TLS 1.0/1.1, so no client here can tell); and
#   makeServer()'s own refusal, which sits behind main.cpp's check -- removing
#   it alone changes nothing a test can see (one layer of two).
# ============================================================
set -uo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
NAAB="${NAAB_BIN:-$REPO/build/naab-lang}"   # NAAB_BIN: measure another build (red-first)
source "$REPO/tests/helpers/trust_setup.sh"; isolate_trust_store

PASS=0; FAIL=0; UNMEAS=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && echo "       -> ${3:0:600}"; }
unmeasurable() { UNMEAS=$((UNMEAS+1)); echo "  UNMEASURABLE [$1] $2"; }

[ -x "$NAAB" ] || { echo "FAIL: naab-lang not built at $NAAB (UNMEASURABLE, not a pass)"; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not available (UNMEASURABLE)"; exit 0; }

W="$(mktemp -d "${TMPDIR:-/tmp}/naab_tls_XXXXXX")"
[ -n "$W" ] && [ -d "$W" ] || { echo "FATAL: could not create work dir"; exit 1; }
PIDS="$W/pids"; : > "$PIDS"
cleanup() {
    while read -r p; do [ -n "$p" ] && kill "$p" 2>/dev/null; done < "$PIDS"
    [ -n "${TLS_KEEP:-}" ] || rm -rf "${W:?}"
}
trap cleanup EXIT

# The HTTP(S) client. Modes: https|http PORT PATH [API_KEY] [BODY]; certsha.
cat > "$W/client.py" <<'PYEOF'
import hashlib, http.client, os, ssl, sys
mode = sys.argv[1]
if mode == "certsha":
    print(hashlib.sha256(ssl.PEM_cert_to_DER_cert(os.environ["TLS_CA_PEM"])).hexdigest())
    sys.exit(0)
port, path = int(sys.argv[2]), "/" + sys.argv[3]   # client() passes it without the slash
key = sys.argv[4] if len(sys.argv) > 4 else ""
body = sys.argv[5] if len(sys.argv) > 5 else ""
headers = {"X-API-Key": key} if key else {}
wait = float(os.environ.get("TLS_PROBE_TIMEOUT", "10"))
if body: headers["Content-Type"] = "application/json"
try:
    if mode == "https":
        ctx = ssl.create_default_context(cadata=os.environ["TLS_CA_PEM"])
        if os.environ.get("TLS_CLIENT_PEM"):
            # A client certificate and its key, as text (a native Windows
            # python cannot open an MSYS path): written to its own temp file.
            import tempfile
            fd, cpath = tempfile.mkstemp(suffix=".pem")
            with os.fdopen(fd, "w") as f:
                f.write(os.environ["TLS_CLIENT_PEM"])
            try:
                ctx.load_cert_chain(cpath)
            finally:
                os.unlink(cpath)
        conn = http.client.HTTPSConnection("127.0.0.1", port, timeout=wait, context=ctx)
    else:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=wait)
    conn.request("POST" if body else "GET", path, body=body or None, headers=headers)
    peer = conn.sock.getpeercert(binary_form=True) if mode == "https" else None
    r = conn.getresponse()
    data = r.read()
    line = "STATUS %d" % r.status
    if peer is not None:
        line += " PEER " + hashlib.sha256(peer).hexdigest()
    sys.stdout.write(line + "\n"); sys.stdout.flush()
    sys.stdout.buffer.write(data); sys.stdout.buffer.write(b"\n")
except Exception as e:
    sys.stdout.write("ERROR %s\n" % type(e).__name__)
PYEOF
# MSYS (build-windows) rewrites an argument that starts with "/" into a Windows
# path before a native program sees it, so the runner's python was asked for
# "C:/.../health" instead of /health: no probe ever read 200, and every arm that
# needs a running server read "did not start" while its server was answering
# (first run on Windows, 769c41e0: 8 arms, TL-00 among them). The request path
# therefore crosses without its leading slash and client.py puts it back.
# TLS_SIMULATE_WINDOWS=1 reproduces what that runner does to the client, so
# both shapes can be checked on Linux: every "/"-leading argument is rewritten
# as MSYS rewrites it, and the client's stdout writes CRLF as a native Windows
# python does (a captured line then ends in "\r").
client() {
    local a args=()
    [ "$1" = certsha ] || set -- "$1" "$2" "${3#/}" "${@:4}"
    for a in "$@"; do
        if [ -n "${TLS_SIMULATE_WINDOWS:-}" ] && [ "${a#/}" != "$a" ]; then a="C:/msys64$a"; fi
        args+=("$a")
    done
    if [ -n "${TLS_SIMULATE_WINDOWS:-}" ]; then
        { echo 'import sys; sys.stdout.reconfigure(newline="\r\n")'; cat "$W/client.py"; } | python3 - "${args[@]}"
    else
        python3 - "${args[@]}" < "$W/client.py"
    fi
}

# Certificates: a config file rather than -subj/-addext, so no argument starts
# with "/" (MSYS would rewrite it as a path) and LibreSSL reads it too.
HAVE_OPENSSL=0
command -v openssl >/dev/null 2>&1 && HAVE_OPENSSL=1
mkcert() {  # DIR NAME -> DIR/NAME.crt DIR/NAME.key
    printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=127.0.0.1\n[v3]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n' > "$1/$2.cnf"
    (cd "$1" && openssl req -x509 -newkey rsa:2048 -nodes -keyout "$2.key" -out "$2.crt" \
        -days 2 -config "$2.cnf" >/dev/null 2>&1)
}

# start_api DIR SCHEME PORT [api args...]: start in DIR, wait until it answers
# on SCHEME (or exits); prints "up" or "down rc=N". The wait is bounded by
# time, not by probes: an https probe of a plain server can hang until its own
# timeout (the server waits for a request line), so each probe gets 2 s and the
# whole wait 15 s.
start_api() {
    local d=$1 scheme=$2 port=$3; shift 3
    ( cd "$d" && exec "$NAAB" api "$port" "$@" > "$d/server.log" 2>&1 ) &
    local pid=$!; echo "$pid" >> "$PIDS"
    local r="" deadline=$(( $(date +%s) + 15 ))
    while [ "$(date +%s)" -lt "$deadline" ]; do
        if ! kill -0 "$pid" 2>/dev/null; then wait "$pid"; echo "down rc=$?"; return; fi
        r=$(TLS_PROBE_TIMEOUT=2 client "$scheme" "$port" /health)
        case "$r" in STATUS\ 200*) echo up; return;; esac
        sleep 0.1
    done
    r=${r%%$'\n'*}
    echo "down rc=timeout, last probe: ${r%$'\r'}"
}
stop_api() { while read -r p; do [ -n "$p" ] && kill "$p" 2>/dev/null; done < "$PIDS"; : > "$PIDS"; sleep 0.2; }
port() { echo $((20000 + RANDOM % 9000)); }
# refuse DIR [api args...] -> sets RC and LOG: the server must exit by itself.
refuse() {
    local d=$1; shift
    (cd "$d" && timeout 20 "$NAAB" api "$(port)" "$@" > "$d/server.log" 2>&1)
    RC=$?; LOG="$(cat "$d/server.log")"
}
cfg() {  # DIR API_JSON [EXTRA]
    printf '{"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},\n "capabilities": {"filesystem": {"mode": "read"}}%s,\n "api": %s}\n' "${3:-}" "$2" > "$1/govern.json"
}

echo "=== naab-lang api over HTTPS ==="

# TL-14 first: it decides whether the HTTPS arms can be measured at all.
VER="$("$NAAB" version 2>&1)"
TLS_BUILT=0
if grep -q "HTTPS for naab-lang api: available" <<<"$VER"; then
    TLS_BUILT=1; pass TL-14 "naab-lang version: HTTPS available"
elif [ -n "${TLS_ASSUME_BUILT:-}" ]; then
    # Measurement aid: run the HTTPS arms against a build that cannot say
    # (an older binary through NAAB_BIN), to see how it behaves on them.
    TLS_BUILT=1; fail TL-14 "this build does not say HTTPS is available (TLS_ASSUME_BUILT: arms run anyway)"
else
    fail TL-14 "this build has no HTTPS (every HTTPS arm below is UNMEASURABLE)" "$(grep -i https <<<"$VER")"
fi

# --- TL-00: plain HTTP when no TLS key is set (the client's control) --------
D="$W/plain"; mkdir -p "$D"; cfg "$D" '{"key": "k-plain"}'
P=$(port); S=$(start_api "$D" http "$P")
if [ "$S" = up ]; then
    [ "$HAVE_OPENSSL" = 1 ] && mkcert "$W" other
    if [ -f "$W/other.crt" ]; then
        R=$(TLS_CA_PEM="$(cat "$W/other.crt")" client https "$P" /health)
    else R="ERROR (no cert to try)"; fi
    if grep -q '^ERROR' <<<"$R"; then
        pass TL-00 "CONTROL: plain HTTP answers, and the https client fails against it"
    else fail TL-00 "CONTROL: the https client did not fail against a plain server" "https probe: $R"; fi
    if grep -q "Serving plain HTTP" "$D/server.log" && grep -q "travel unencrypted" "$D/server.log"; then
        pass TL-00b "the plain server says requests and keys travel unencrypted"
    else fail TL-00b "the plain server does not say it is unencrypted" "$(head -c 300 "$D/server.log")"; fi
else fail TL-00 "CONTROL: plain server did not start ($S)" "$(head -c 400 "$D/server.log")"; fi
stop_api

if [ "$HAVE_OPENSSL" != 1 ] || [ "$TLS_BUILT" != 1 ]; then
    for a in TL-01 TL-02 TL-03 TL-04 TL-05a TL-05b TL-06 TL-07 TL-08 TL-08p TL-09 TL-12 TL-15 TL-15c TL-16 TL-16c TL-16n \
             TL-17 TL-17b TL-17c TL-18a TL-18b TL-18c TL-19 TL-19c TL-20 TL-20c; do
        unmeasurable "$a" "needs the openssl command and an HTTPS build (openssl=$HAVE_OPENSSL https=$TLS_BUILT)"
    done
else
    T="$W/tls"; mkdir -p "$T"; mkcert "$T" srv; mkcert "$T" alt
    export TLS_CA_PEM="$(cat "$T/srv.crt")"
    CERT_SHA="$(client certsha)"; CERT_SHA="${CERT_SHA%$'\r'}"   # CRLF on Windows

    # --- TL-01..03: HTTPS, the right certificate, no plain HTTP, auth ---
    cfg "$T" '{"key": "k-tls", "tls_cert": "srv.crt", "tls_key": "srv.key"}'
    P=$(port); S=$(start_api "$T" https "$P")
    if [ "$S" = up ]; then
        R=$(client https "$P" /health)
        if grep -q "^STATUS 200 PEER $CERT_SHA" <<<"$R" && grep -q "Serving HTTPS" "$T/server.log"; then
            pass TL-01 "HTTPS answers with the configured certificate (verified, sha256 matches)"
        else fail TL-01 "HTTPS did not present the configured certificate" "$R"; fi
        R=$(client http "$P" /health)
        if grep -q '^ERROR' <<<"$R"; then pass TL-02 "plain HTTP to the HTTPS port gets no HTTP response ($R)"
        else fail TL-02 "the HTTPS port answered plain HTTP" "$R"; fi
        R1=$(client https "$P" /api/v1/stats); R2=$(client https "$P" /api/v1/stats k-tls)
        if grep -q '^STATUS 401' <<<"$R1" && grep -q '^STATUS 200' <<<"$R2"; then
            pass TL-03 "the API key still decides over HTTPS (401 without, 200 with)"
        else fail TL-03 "auth over HTTPS wrong" "without: $R1 | with: $R2"; fi
    else
        for a in TL-01 TL-02 TL-03; do fail "$a" "the HTTPS server did not start ($S)" "$(head -c 500 "$T/server.log")"; done
    fi
    stop_api

    # --- TL-04: relative to govern.json, from a subdirectory ---
    mkdir -p "$T/sub"
    P=$(port); S=$(start_api "$T/sub" https "$P")
    R=$(client https "$P" /health)
    if [ "$S" = up ] && grep -q "^STATUS 200 PEER $CERT_SHA" <<<"$R"; then
        pass TL-04 "started in a subdirectory, the paths still resolve against govern.json's directory"
    else fail TL-04 "relative TLS paths did not resolve against the project ($S)" "$R; $(head -c 400 "$T/sub/server.log")"; fi
    stop_api

    # --- TL-15: a chain with an intermediate (A248(b)) ---
    # Each certificate from its own config file (no argument starts with "/").
    # The extensions are what Python's default context checks under
    # VERIFY_X509_STRICT (3.13+): CA certificates with keyUsage and a
    # subject key id, every certificate below the root with an authority key id.
    C="$W/chain"; mkdir -p "$C"
    printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=NAAb test root\n[v3]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n' > "$C/root.cnf"
    printf '[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=NAAb test intermediate\n[v3]\nbasicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n' > "$C/int.cnf"
    printf '[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=127.0.0.1\n[v3]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n' > "$C/leaf.cnf"
    if (cd "$C" && openssl req -x509 -newkey rsa:2048 -nodes -keyout root.key -out root.crt -days 2 -config root.cnf \
          && openssl req -newkey rsa:2048 -nodes -keyout int.key -out int.csr -config int.cnf \
          && openssl x509 -req -in int.csr -CA root.crt -CAkey root.key -set_serial 2 -out int.crt -days 2 \
               -extfile int.cnf -extensions v3 \
          && openssl req -newkey rsa:2048 -nodes -keyout leaf.key -out leaf.csr -config leaf.cnf \
          && openssl x509 -req -in leaf.csr -CA int.crt -CAkey int.key -set_serial 3 -out leaf.crt -days 2 \
               -extfile leaf.cnf -extensions v3) >/dev/null 2>&1; then
        cat "$C/leaf.crt" "$C/int.crt" > "$C/fullchain.crt"
        ROOT_PEM="$(cat "$C/root.crt")"; BOTH_PEM="$(cat "$C/root.crt" "$C/int.crt")"
        LEAF_SHA="$(TLS_CA_PEM="$(cat "$C/leaf.crt")" client certsha)"; LEAF_SHA="${LEAF_SHA%$'\r'}"
        cfg "$C" '{"key": "k-chain", "tls_cert": "fullchain.crt", "tls_key": "leaf.key"}'
        P=$(port); S=$(TLS_CA_PEM="$ROOT_PEM" start_api "$C" https "$P")
        R=$(TLS_CA_PEM="$ROOT_PEM" client https "$P" /health)
        if [ "$S" = up ] && grep -q "^STATUS 200 PEER $LEAF_SHA" <<<"$R"; then
            pass TL-15 "a leaf + intermediate chain is served whole: a client trusting only the root verifies it"
        else fail TL-15 "the chain was not served whole ($S)" "$R; $(head -c 400 "$C/server.log")"; fi
        stop_api
        cfg "$C" '{"key": "k-chain", "tls_cert": "leaf.crt", "tls_key": "leaf.key"}'
        P=$(port); S=$(TLS_CA_PEM="$BOTH_PEM" start_api "$C" https "$P")
        R=$(TLS_CA_PEM="$ROOT_PEM" client https "$P" /health)
        if [ "$S" = up ] && grep -q '^ERROR' <<<"$R"; then
            pass TL-15c "CONTROL: the leaf alone is served, and a client trusting only the root cannot verify it"
        else fail TL-15c "CONTROL: the root-only client verified a leaf served without its intermediate ($S)" "$R"; fi
        stop_api
    else
        fail TL-15 "could not make a certificate chain with openssl"; unmeasurable TL-15c "no chain"
    fi

    # --- TL-17..20: client certificates, api.tls_client_ca (A248(a), the
    # owner's decision of 2026-12-21) ---
    # A client CA and a client certificate it signed, and the same from an
    # unrelated CA. Extensions as TL-15's: Python's strict checks and
    # OpenSSL's client purpose (extendedKeyUsage clientAuth).
    M="$W/mtls"; mkdir -p "$M"; cp "$T"/srv.* "$M/"
    printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=NAAb test client CA\n[v3]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n' > "$M/ca.cnf"
    printf '[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=naab test client\n[v3]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=clientAuth\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n' > "$M/cl.cnf"
    mkclient() {  # PREFIX: PREFIXca.crt and PREFIXcl.pem (client cert + key)
        (cd "$M" && openssl req -x509 -newkey rsa:2048 -nodes -keyout "$1ca.key" -out "$1ca.crt" -days 2 -config ca.cnf \
          && openssl req -newkey rsa:2048 -nodes -keyout "$1cl.key" -out "$1cl.csr" -config cl.cnf \
          && openssl x509 -req -in "$1cl.csr" -CA "$1ca.crt" -CAkey "$1ca.key" -set_serial 7 -out "$1cl.crt" -days 2 \
               -extfile cl.cnf -extensions v3 && cat "$1cl.crt" "$1cl.key" > "$1cl.pem") >/dev/null 2>&1
    }
    if mkclient good && mkclient other; then
        GOOD_CL="$(cat "$M/goodcl.pem")"; OTHER_CL="$(cat "$M/othercl.pem")"
        cfg "$M" '{"key": "k-m", "tls_cert": "srv.crt", "tls_key": "srv.key", "tls_client_ca": "goodca.crt"}'
        P=$(port); S=$(TLS_CLIENT_PEM="$GOOD_CL" start_api "$M" https "$P")
        if [ "$S" = up ]; then
            R0=$(client https "$P" /health)
            R1=$(TLS_CLIENT_PEM="$OTHER_CL" client https "$P" /health)
            R2=$(TLS_CLIENT_PEM="$GOOD_CL" client https "$P" /health)
            if grep -q '^ERROR' <<<"$R0" && grep -q "Client certificates required" "$M/server.log"; then
                pass TL-17 "with api.tls_client_ca set, a client without a certificate is refused at the handshake"
            else fail TL-17 "a client without a certificate was served" "$R0 | $(head -c 300 "$M/server.log")"; fi
            if grep -q '^ERROR' <<<"$R1"; then pass TL-17b "a client certificate another CA signed is refused"
            else fail TL-17b "a certificate from another CA was accepted" "$R1"; fi
            if grep -q '^STATUS 200' <<<"$R2"; then pass TL-17c "CONTROL: a certificate the configured CA signed is served"
            else fail TL-17c "CONTROL: the right client certificate was refused, so TL-17/17b prove nothing" "$R2"; fi
        else
            for a in TL-17 TL-17b TL-17c; do fail "$a" "the mTLS server did not start ($S)" "$(head -c 500 "$M/server.log")"; done
        fi
        stop_api

        # TL-18: refusals -- exit 4, nothing served
        cfg "$M" '{"tls_client_ca": "goodca.crt"}'; refuse "$M"
        if [ "$RC" = 4 ] && grep -q "api.tls_client_ca is set but api.tls_cert and api.tls_key are not" <<<"$LOG" && ! grep -q Serving <<<"$LOG"; then
            pass TL-18a "a client CA without HTTPS refuses to start (exit 4)"
        else fail TL-18a "a client CA without HTTPS was not refused (rc=$RC)" "$LOG"; fi
        cfg "$M" '{"tls_cert": "srv.crt", "tls_key": "srv.key", "tls_client_ca": "missing-ca.crt"}'; refuse "$M"
        if [ "$RC" = 4 ] && grep -q "api.tls_client_ca) does not exist" <<<"$LOG" && ! grep -q Serving <<<"$LOG"; then
            pass TL-18b "a client CA file that does not exist refuses to start (exit 4)"
        else fail TL-18b "a missing client CA file was not refused (rc=$RC)" "$LOG"; fi
        printf 'not a certificate\n' > "$M/junkca.crt"
        cfg "$M" '{"tls_cert": "srv.crt", "tls_key": "srv.key", "tls_client_ca": "junkca.crt"}'; refuse "$M"
        if [ "$RC" = 4 ] && grep -q "could not be read as PEM certificates" <<<"$LOG" && ! grep -q Serving <<<"$LOG"; then
            pass TL-18c "a client CA file holding no PEM certificate refuses to start (exit 4)"
        else fail TL-18c "a non-PEM client CA file was not refused (rc=$RC)" "$LOG"; fi

        # TL-19: an /execute program may not read the client CA file (it decides
        # whom the server trusts at its next start); TL-19c it reads the cert.
        cfg "$M" '{"key": "k-m", "tls_cert": "srv.crt", "tls_key": "srv.key", "tls_client_ca": "goodca.crt"}'
        P=$(port); S=$(TLS_CLIENT_PEM="$GOOD_CL" start_api "$M" https "$P")
        CA_MARK="$(sed -n 2p "$M/goodca.crt" | cut -c1-24)"; CRT_MARK="$(sed -n 2p "$M/srv.crt" | cut -c1-24)"
        if [ "$S" = up ]; then
            RK=$(TLS_CLIENT_PEM="$GOOD_CL" client https "$P" /api/v1/execute k-m '{"code": "use file\nmain { print(file.read(\"goodca.crt\")) }"}')
            RC_=$(TLS_CLIENT_PEM="$GOOD_CL" client https "$P" /api/v1/execute k-m '{"code": "use file\nmain { print(file.read(\"srv.crt\")) }"}')
            if grep -q '^STATUS 501' <<<"$RK"; then
                unmeasurable TL-19 "/execute is not available on this platform (501)"; unmeasurable TL-19c "/execute is not available (501)"
            else
                if grep -q '"exit_code": 0' <<<"$RC_" && grep -qF "$CRT_MARK" <<<"$RC_"; then
                    pass TL-19c "CONTROL: an /execute program over mTLS reads the certificate"
                else fail TL-19c "CONTROL: the certificate read failed, so TL-19 proves nothing" "$RC_"; fi
                if grep -q '"exit_code": 3' <<<"$RK" && ! grep -qF "$CA_MARK" <<<"$RK"; then
                    pass TL-19 "an /execute program cannot read the client CA file (exit 3)"
                else fail TL-19 "an /execute program read the client CA file" "$(head -c 300 <<<"$RK")"; fi
            fi
        else fail TL-19 "the mTLS server did not start ($S)" "$(head -c 400 "$M/server.log")"; fi
        stop_api

        # TL-20: an extends child keeps its parent's client CA (A98's rule). The
        # parent lives in base/ with its CA, so the CA path is the parent's,
        # anchored to its own directory. TL-20c: the child is served HTTPS at all.
        mkdir -p "$M/base"; cp "$M/goodca.crt" "$M/base/pca.crt"
        printf '{"version": "5.0", "mode": "enforce", "api": {"tls_client_ca": "pca.crt"}}\n' > "$M/base/parent.json"
        cfg "$M" '{"key": "k-m", "tls_cert": "srv.crt", "tls_key": "srv.key"}' ', "extends": "./base/parent.json"'
        P=$(port); S=$(TLS_CLIENT_PEM="$GOOD_CL" start_api "$M" https "$P")
        if [ "$S" = up ]; then
            R0=$(client https "$P" /health); R2=$(TLS_CLIENT_PEM="$GOOD_CL" client https "$P" /health)
            if grep -q '^STATUS 200' <<<"$R2"; then pass TL-20c "CONTROL: the extends child is served to a client with the parent's CA's certificate"
            else fail TL-20c "CONTROL: the child refused the right client certificate" "$R2"; fi
            if grep -q '^ERROR' <<<"$R0"; then pass TL-20 "an extends child keeps its parent's api.tls_client_ca: no certificate, no service"
            else fail TL-20 "the extends child served a client without a certificate" "$R0"; fi
        else
            fail TL-20 "the extends child did not start ($S)" "$(head -c 500 "$M/server.log")"; unmeasurable TL-20c "no server"
        fi
        stop_api
    else
        for a in TL-17 TL-17b TL-17c TL-18a TL-18b TL-18c TL-19 TL-19c TL-20 TL-20c; do fail "$a" "could not make client certificates with openssl"; done
    fi

    # --- TL-05..09: refusals; the server must exit by itself with 4 ---
    expect_refusal() {  # ID DESC PATTERN
        if [ "$RC" = 4 ] && grep -q "$3" <<<"$LOG" && grep -q "was not started" <<<"$LOG" && \
           ! grep -q "Serving" <<<"$LOG"; then
            pass "$1" "$2: exit 4, nothing served"
        else fail "$1" "$2 was not refused (rc=$RC; 124 = it served until the timeout)" "$LOG"; fi
    }
    R5="$W/r5"; mkdir -p "$R5"; cp "$T"/srv.* "$T"/alt.* "$R5/"
    cfg "$R5" '{"tls_cert": "srv.crt"}'; refuse "$R5"
    expect_refusal TL-05a "a certificate without its key" "api.tls_cert is set but api.tls_key is not"
    cfg "$R5" '{"tls_key": "srv.key"}'; refuse "$R5"
    expect_refusal TL-05b "a key without its certificate" "api.tls_key is set but api.tls_cert is not"
    cfg "$R5" '{"tls_cert": "missing.crt", "tls_key": "srv.key"}'; refuse "$R5"
    expect_refusal TL-06 "a certificate file that does not exist" "does not exist"
    cfg "$R5" '{"tls_cert": "srv.crt", "tls_key": "alt.key"}'; refuse "$R5"
    expect_refusal TL-07 "a key that does not match the certificate" "does not match"
    (cd "$R5" && openssl pkey -in srv.key -aes256 -passout pass:pw -out enc.key >/dev/null 2>&1)
    if [ -s "$R5/enc.key" ]; then
        cfg "$R5" '{"tls_cert": "srv.crt", "tls_key": "enc.key"}'; refuse "$R5" </dev/null
        expect_refusal TL-08 "an encrypted key" "unencrypted PEM key"
        if command -v script >/dev/null 2>&1 && script -qec true /dev/null >/dev/null 2>&1; then
            P=$(port)
            (cd "$R5" && timeout 20 script -qec "'$NAAB' api $P" /dev/null > "$R5/pty.log" 2>&1 </dev/null)
            RC=$?; LOG="$(cat "$R5/pty.log")"
            expect_refusal TL-08p "an encrypted key under a terminal (no passphrase prompt)" "unencrypted PEM key"
        else unmeasurable TL-08p "no util-linux script to give the server a terminal"; fi
    else
        fail TL-08 "could not make an encrypted key with openssl"; unmeasurable TL-08p "no encrypted key"
    fi
    printf 'not a certificate\n' > "$R5/junk.crt"
    cfg "$R5" '{"tls_cert": "junk.crt", "tls_key": "srv.key"}'; refuse "$R5"
    expect_refusal TL-09 "a certificate file that is not PEM" "could not be read as a PEM certificate"

    # --- TL-12: an /execute program cannot read the TLS key (POSIX) ---
    cfg "$T" '{"key": "k-tls", "tls_cert": "srv.crt", "tls_key": "srv.key"}'
    P=$(port); S=$(start_api "$T" https "$P")
    KEY_MARK="$(sed -n 2p "$T/srv.key" | cut -c1-24)"
    CRT_MARK="$(sed -n 2p "$T/srv.crt" | cut -c1-24)"
    if [ "$S" = up ]; then
        RK=$(client https "$P" /api/v1/execute k-tls '{"code": "use file\nmain { print(file.read(\"srv.key\")) }"}')
        RC_=$(client https "$P" /api/v1/execute k-tls '{"code": "use file\nmain { print(file.read(\"srv.crt\")) }"}')
        if grep -q '^STATUS 501' <<<"$RK"; then
            unmeasurable TL-12 "/execute is not available on this platform (501)"
            unmeasurable TL-12c "/execute is not available on this platform (501)"
        else
            if grep -q '"exit_code": 0' <<<"$RC_" && grep -qF "$CRT_MARK" <<<"$RC_"; then
                pass TL-12c "CONTROL: an /execute program reads the certificate"
            else fail TL-12c "CONTROL: the certificate read failed, so TL-12 proves nothing" "$RC_"; fi
            if grep -q '"exit_code": 3' <<<"$RK" && ! grep -qF "$KEY_MARK" <<<"$RK"; then
                pass TL-12 "an /execute program cannot read the TLS private key (exit 3, nothing leaked)"
            else fail TL-12 "an /execute program read the TLS private key" "$(head -c 300 <<<"$RK")"; fi
        fi
    else fail TL-12 "the HTTPS server did not start ($S)" "$(head -c 400 "$T/server.log")"; fi
    stop_api

    # --- TL-16: a shell block cannot read the TLS key under Landlock (A248(d)) ---
    source "$REPO/tests/helpers/landlock.sh"
    SH_KEY='{"code": "main {\n  let r = <<sh\ncat srv.key\n>>\n  print(\"SH-READ \" + r)\n}"}'
    SH_CRT='{"code": "main {\n  let r = <<sh\ncat srv.crt\n>>\n  print(\"SH-READ \" + r)\n}"}'
    LLA="$(ll_abi "$NAAB")"
    if [ -z "$LLA" ]; then
        for a in TL-16 TL-16c TL-16n; do unmeasurable "$a" "naab-lang reports no Landlock here"; done
    else
        # cfg16 DIR: TL-12's project with shell enabled for the block
        cfg "$T" '{"key": "k-tls", "tls_cert": "srv.crt", "tls_key": "srv.key"}' ', "languages": {"allowed": ["shell"]}'
        P=$(port); S=$(start_api "$T" https "$P")
        if [ "$S" = up ]; then
            RK=$(client https "$P" /api/v1/execute k-tls "$SH_KEY")
            RC_=$(client https "$P" /api/v1/execute k-tls "$SH_CRT")
            if grep -q '^STATUS 501' <<<"$RK"; then
                for a in TL-16 TL-16c TL-16n; do unmeasurable "$a" "/execute is not available on this platform (501)"; done
            else
                if grep -qF "$CRT_MARK" <<<"$RC_"; then
                    pass TL-16c "CONTROL: a shell block in an /execute program reads the certificate under Landlock"
                    if ! grep -qF "$KEY_MARK" <<<"$RK"; then
                        pass TL-16 "a shell block in an /execute program cannot read the TLS key under Landlock"
                    else fail TL-16 "a shell block read the TLS key under Landlock" "$(head -c 300 <<<"$RK")"; fi
                else
                    fail TL-16c "CONTROL: the shell block did not read the certificate, so TL-16 proves nothing" "$RC_"
                    unmeasurable TL-16 "the shell block did not run"
                fi
            fi
        else fail TL-16c "the HTTPS server did not start ($S)" "$(head -c 400 "$T/server.log")"; fi
        stop_api
        if ll_control_usable "$NAAB"; then
            printf '#!/bin/sh\nexec python3 "%s" "%s" "$@"\n' "$LL_NOLL" "$NAAB" > "$W/naab_noll.sh"; chmod +x "$W/naab_noll.sh"
            P=$(port); S=$(NAAB="$W/naab_noll.sh" start_api "$T" https "$P")
            if [ "$S" = up ]; then
                RK=$(client https "$P" /api/v1/execute k-tls "$SH_KEY")
                if grep -qF "$KEY_MARK" <<<"$RK"; then
                    pass TL-16n "PINNED (CONTRA-013): without Landlock a shell block reads the TLS key"
                else fail TL-16n "PINNED changed: without Landlock the shell block did not read the key -- update A248(d)" "$(head -c 300 <<<"$RK")"; fi
            else fail TL-16n "the HTTPS server under no_landlock.py did not start ($S)" "$(head -c 400 "$T/server.log")"; fi
            stop_api
        else unmeasurable TL-16n "tools/oscage/no_landlock.py cannot remove Landlock here"; fi
    fi
fi

# --- TL-10: A235, a govern.json that does not load ----------------------------
B="$W/broken"; mkdir -p "$B"
printf '{"version": "5.0", "mode": "enforce", "api": {"key": "k-broken"}, BROKEN\n' > "$B/govern.json"
refuse "$B"; RC1=$RC; L1="$LOG"
refuse "$B" --no-governance; RC2=$RC; L2="$LOG"
if [ "$RC1" = 4 ] && [ "$RC2" = 4 ] && grep -q "could not be loaded" <<<"$L1" && \
   grep -q "The server was not started" <<<"$L2"; then
    pass TL-10 "A235: a govern.json that does not load refuses to start, with and without --no-governance"
else fail TL-10 "A235: the server started beside a govern.json that does not load" "rc=$RC1/$RC2 $L1"; fi
N="$W/none"; mkdir -p "$N"
P=$(port); S=$(start_api "$N" http "$P")
if [ "$S" = up ]; then pass TL-10c "CONTROL: with no govern.json at all the server still starts"
else fail TL-10c "CONTROL: the server did not start without a govern.json ($S)" "$(head -c 300 "$N/server.log")"; fi
stop_api

# --- TL-11: A233, api values the loader would drop ---------------------------
Y="$W/types"; mkdir -p "$Y"
ty_refused=0; ty_total=0; ty_bad=""
for shape in '"x"' '{"key": 5}' '{"tls_cert": true}' '{"tls_key": 7}' '{"keys": {}}' \
             '{"keys": ["k-a"]}' '{"keys": [{"key": 5}]}' '{"keys": [{"name": "n"}]}' \
             '{"keys": [{"key": "k-a", "scopes": "check"}]}' '{"keys": [{"key": "k-a", "scopes": [1]}]}' \
             '{"tls_client_ca": 3}'; do
    ty_total=$((ty_total+1))
    cfg "$Y" "$shape"; refuse "$Y"
    if [ "$RC" = 4 ] && grep -q '"api' <<<"$LOG" && grep -q "config is refused" <<<"$LOG"; then
        ty_refused=$((ty_refused+1))
    else ty_bad="$ty_bad | $shape rc=$RC"; fi
done
if [ "$ty_refused" = "$ty_total" ]; then pass TL-11 "A233: all $ty_total ill-typed api values refuse the config"
else fail TL-11 "A233: $((ty_total-ty_refused)) of $ty_total ill-typed api values loaded" "$ty_bad"; fi
cfg "$Y" '{"keys": [{"key": "k-chk", "name": "checker", "scopes": ["check"]}, {"key": "k-all", "scopes": []}]}'
P=$(port); S=$(start_api "$Y" http "$P")
R1=$(client http "$P" /api/v1/stats k-chk); R2=$(client http "$P" /api/v1/stats k-all)
if [ "$S" = up ] && grep -q '^STATUS 403' <<<"$R1" && grep -q '^STATUS 200' <<<"$R2"; then
    pass TL-11c "CONTROL: well-typed keys load; a check-only key is refused /stats, an unscoped key is not"
else fail TL-11c "CONTROL: well-typed api keys did not behave ($S)" "chk: $R1 | all: $R2 | $(head -c 300 "$Y/server.log")"; fi
stop_api

# --- TL-13: no no-effect warning for the TLS keys ------------------------------
V="$W/warn"; mkdir -p "$V"
printf 'main { print("ok") }\n' > "$V/p.naab"
cfg "$V" '{"tls_cert": "c.pem", "tls_key": "k.pem"}' ', "limits": {"memory": {"per_block_mb": 64}}'
OUT="$(cd "$V" && "$NAAB" run p.naab 2>&1)"
if grep -q "per_block_mb" <<<"$OUT"; then pass TL-13c "CONTROL: a still-warned setting warns in the same run"
else fail TL-13c "CONTROL: the no-effect warning did not fire, so TL-13 proves nothing" "$OUT"; fi
if ! grep -q "api.tls_" <<<"$OUT"; then pass TL-13 "setting api.tls_cert/api.tls_key draws no no-effect warning"
else fail TL-13 "the TLS keys are still warned as doing nothing" "$(grep 'api.tls_' <<<"$OUT")"; fi

echo
echo "=== Results: $PASS passed, $FAIL failed, $UNMEAS unmeasurable ==="
[ "$FAIL" -eq 0 ]
