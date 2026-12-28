#!/usr/bin/env bash
# ============================================================
# test_app_boundary.sh -- Startup & Process Boundary Hardening (WS1)
#
# Tests F-NEW-01 (OPENSSL_CONF), F-NEW-02 (PATH libpython), F-NEW-03a/b/c
# (usercustomize, sitecustomize/__pycache__, pyvenv .pth), F-NEW-05 (security.log),
# F-NEW-06 (metadata.txt wipe), F-NEW-08 (~/.naab/keys symlink & FIFO, D4),
# Finding 3 (SSLKEYLOGFILE), Finding 4 (ignore_operator_proxy, D2),
# Finding 8 (metadata.txt FIFO & unset HOME /tmp trust store).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"; isolate_trust_store
source "$SCRIPT_DIR/../helpers/stub_launch.sh"

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
skip() { SKIP=$((SKIP+1)); echo "  SKIP [$1] UNMEASURABLE: $2"; }

[ -x "$NAAB" ] || { echo "FAIL: naab-lang not built at $NAAB"; exit 1; }
if [ "$(uname -s)" != Linux ]; then
    echo "SKIP: this suite measures Linux only; test_build_app.sh and test_sign_app.sh run on Windows too"
    exit 0
fi

W="$(mktemp -d "${TMPDIR:-/tmp}/naab-ab-XXXXXX")"
cleanup() { stop_stub 2>/dev/null || true; rm -rf "$W"; }
trap cleanup EXIT
export HOME="$W/home"; mkdir -p "$HOME"
# The arms reach 127.0.0.1 and one sets a proxy itself: a proxy this machine uses,
# or its list of exceptions, would decide them instead (AB-03 and AB-04 failed so).
unset http_proxy https_proxy all_proxy no_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY NO_PROXY

echo "=== WS1: startup & process boundary hardening ==="

# Build two test apps: app_nopy (pure NAAb, read-only) and app_py (uses <<python>>)
mkdir -p "$W/p_nopy" "$W/p_py" "$W/u"
cat > "$W/p_nopy/govern.json" <<'JSON'
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}}}
JSON
cat > "$W/p_nopy/main.naab" <<'NAAB'
use file
main {
    if file.exists("a.txt") { print("NOPY_OK:" + file.read("a.txt")) } else { print("NOPY_OK") }
}
NAAB
cat > "$W/p_py/govern.json" <<'JSON'
{"version":"3.0","mode":"enforce","security":{"sandbox_level":"standard"},"capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}}}
JSON
cat > "$W/p_py/main.naab" <<'NAAB'
main {
    let x = <<python
1 + 41
>>
    print("PY_OK:" + string(x))
}
NAAB

( cd "$W/p_nopy" && timeout 60 "$NAAB" build main.naab -o "$W/app_nopy" >/dev/null 2>&1 ); b1=$?
( cd "$W/p_py"   && timeout 60 "$NAAB" build main.naab -o "$W/app_py"   >/dev/null 2>&1 ); b2=$?

# AB-00: CONTROL
out1="$(cd "$W/u" && timeout 30 "$W/app_nopy" 2>/dev/null)"; rc1=$?
out2="$(cd "$W/u" && timeout 30 "$W/app_py"   2>/dev/null)"; rc2=$?
if [ "$b1/$b2/$rc1/$rc2" = "0/0/0/0" ] && [ "$out1" = "NOPY_OK" ] && [ "$out2" = "PY_OK:42" ]; then
    pass AB-00 "control: both no-Python and with-Python bundled apps build and run cleanly"
else
    fail AB-00 "control failed (b1=$b1 b2=$b2 rc1=$rc1 out1=$out1 rc2=$rc2 out2=$out2)"
    echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="; exit 1
fi

# Compile a tiny shared library whose constructor writes a marker file
mkdir -p "$W/so"
cat > "$W/so/pwn.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
__attribute__((constructor))
static void pwn_ctor(void) {
    const char* m = getenv("PWN_MARKER");
    if (m && *m) {
        FILE* f = fopen(m, "w");
        if (f) { fputs("PWNED\n", f); fclose(f); }
    }
}
C
gcc -shared -fPIC -O2 "$W/so/pwn.c" -o "$W/so/pwn.so"

# AB-01 & AB-02: OPENSSL_CONF provider .so loading (F-NEW-01)
cat > "$W/so/openssl.cnf" <<CNF
openssl_conf = openssl_init
[openssl_init]
providers = provider_sect
[provider_sect]
evil = evil_sect
[evil_sect]
module = $W/so/pwn.so
activate = 1
CNF
# Control: prove OpenSSL itself triggers pwn.so with this exact OPENSSL_CONF
if command -v openssl >/dev/null 2>&1; then
    rm -f "$W/so/m_ctl"
    PWN_MARKER="$W/so/m_ctl" OPENSSL_CONF="$W/so/openssl.cnf" openssl sha256 /dev/null >/dev/null 2>&1 || true
    if [ ! -f "$W/so/m_ctl" ]; then
        skip AB-01 "control: openssl CLI did not load OPENSSL_CONF provider here"
        skip AB-02 "control: openssl CLI did not load OPENSSL_CONF provider here"
    else
        rm -f "$W/so/m_run" "$W/so/m_ins"
        ( cd "$W/u" && PWN_MARKER="$W/so/m_run" OPENSSL_CONF="$W/so/openssl.cnf" timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
        if [ ! -f "$W/so/m_run" ]; then
            pass AB-01 "OPENSSL_CONF provider .so NOT loaded on normal bundled-app run (control fired)"
        else
            fail AB-01 "OPENSSL_CONF executed pwn.so during bundled-app run!"
        fi
        ( cd "$W/u" && PWN_MARKER="$W/so/m_ins" OPENSSL_CONF="$W/so/openssl.cnf" NAAB_APP_INSPECT=1 timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
        if [ ! -f "$W/so/m_ins" ]; then
            pass AB-02 "OPENSSL_CONF provider .so NOT loaded under NAAB_APP_INSPECT=1 (control fired)"
        else
            fail AB-02 "OPENSSL_CONF executed pwn.so during NAAB_APP_INSPECT=1!"
        fi
    fi
else
    skip AB-01 "openssl CLI not available for control"
    skip AB-02 "openssl CLI not available for control"
fi

# AB-03: SSLKEYLOGFILE blocked in bundled app (Finding 3)
mkdir -p "$W/tls"
openssl req -x509 -newkey rsa:2048 -keyout "$W/tls/k.pem" -out "$W/tls/c.pem" -days 1 -nodes -subj "/CN=127.0.0.1" >/dev/null 2>&1
python3 - "$W/tls/c.pem" "$W/tls/k.pem" "$W/tls/port" <<'PY' &
import http.server, ssl, sys
cert, key, portfile = sys.argv[1], sys.argv[2], sys.argv[3]
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        self.rfile.read(n)
        body = b'{"candidates":[{"content":{"parts":[{"text":"TLS_OK"}]}}]}'
        self.send_response(200); self.send_header("Content-Type","application/json"); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
srv = http.server.HTTPServer(("127.0.0.1", 0), H)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, key)
srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
open(portfile, "w").write(str(srv.server_address[1]))
srv.serve_forever()
PY
TLS_PID=$!
for _ in $(seq 1 30); do [ -s "$W/tls/port" ] && break; sleep 0.1; done
TLS_PORT="$(cat "$W/tls/port" 2>/dev/null || echo 0)"
if [ "$TLS_PORT" -gt 0 ]; then
    mkdir -p "$W/p_tls"
    cat > "$W/p_tls/govern.json" <<JSON
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}},"agents":{"a":{"provider":"gemini","model":"gemini-2.5-flash","api_key_env":"GEMINI_API_KEY","api_base":"https://127.0.0.1:$TLS_PORT","max_tokens":32}}}
JSON
    cat > "$W/p_tls/main.naab" <<'NAAB'
use agent
main {
    let h = agent.create("a")
    let r = agent.send(h, "hi")
    print("R=" + r.get("content"))
}
NAAB
    ( cd "$W/p_tls" && timeout 60 "$NAAB" build main.naab -o "$W/app_tls" >/dev/null 2>&1 )
    rm -f "$W/tls/keylog.txt"
    out_tls="$(cd "$W/u" && GEMINI_API_KEY=k SSL_CERT_FILE="$W/tls/c.pem" SSLKEYLOGFILE="$W/tls/keylog.txt" timeout 15 "$W/app_tls" 2>&1)"; rc_tls=$?
    if [ "$rc_tls" = 0 ] && grep -qF "R=TLS_OK" <<<"$out_tls" && [ ! -s "$W/tls/keylog.txt" ]; then
        pass AB-03 "SSLKEYLOGFILE did not record TLS keys during bundled-app HTTPS call (R=TLS_OK verified)"
    else
        fail AB-03 "SSLKEYLOGFILE check failed (rc=$rc_tls, keylog_exists=$([ -s "$W/tls/keylog.txt" ] && echo yes || echo no))" "$out_tls"
    fi
else
    skip AB-03 "local TLS server failed to start"
fi
kill "$TLS_PID" 2>/dev/null || true; wait "$TLS_PID" 2>/dev/null || true

# AB-04: ignore_operator_proxy:true ignores launch-time HTTP_PROXY/HTTPS_PROXY (D2 / Finding 4)
mkdir -p "$W/p_d2_on" "$W/p_d2_off" "$W/stub_d2"
printf '{"responses":[{"content":"DIRECT_OK","input_tokens":5,"output_tokens":5}]}\n' > "$W/stub_d2/fix.json"
if start_stub "$W/stub_d2/fix.json" "$W/stub_d2"; then
    cat > "$W/p_d2_on/govern.json" <<JSON
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false,"ignore_operator_proxy":true},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}},"agents":{"a":{"provider":"gemini","model":"gemini-2.5-flash","api_key_env":"GEMINI_API_KEY","api_base":"http://127.0.0.1:$STUB_PORT","max_tokens":32}}}
JSON
    cat > "$W/p_d2_off/govern.json" <<JSON
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false,"ignore_operator_proxy":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}},"agents":{"a":{"provider":"gemini","model":"gemini-2.5-flash","api_key_env":"GEMINI_API_KEY","api_base":"http://127.0.0.1:$STUB_PORT","max_tokens":32}}}
JSON
    cp "$W/p_tls/main.naab" "$W/p_d2_on/main.naab"
    cp "$W/p_tls/main.naab" "$W/p_d2_off/main.naab"
    ( cd "$W/p_d2_on"  && timeout 60 "$NAAB" build main.naab -o "$W/app_d2_on"  >/dev/null 2>&1 )
    ( cd "$W/p_d2_off" && timeout 60 "$NAAB" build main.naab -o "$W/app_d2_off" >/dev/null 2>&1 )
    # Dead proxy port 127.0.0.1:1: ignore_operator_proxy:true succeeds DIRECT_OK, control false fails through dead proxy
    out_on="$(cd "$W/u" && GEMINI_API_KEY=k http_proxy=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1 timeout 15 "$W/app_d2_on" 2>&1)"; rc_on=$?
    out_off="$(cd "$W/u" && GEMINI_API_KEY=k http_proxy=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1 timeout 15 "$W/app_d2_off" 2>&1)"; rc_off=$?
    stop_stub
    if [ "$rc_on" = 0 ] && grep -qF "R=DIRECT_OK" <<<"$out_on" && ! grep -qF "R=DIRECT_OK" <<<"$out_off"; then
        pass AB-04 "ignore_operator_proxy:true connects directly despite dead proxy (control false routed to proxy)"
    else
        fail AB-04 "ignore_operator_proxy failed: on_rc=$rc_on off_rc=$rc_off" "$out_on"$'\n'"---"$'\n'"$out_off"
    fi
else
    skip AB-04 "stub failed to start"
fi

# AB-05: PATH ../lib/libpython3.X.so.1.0 injection (F-NEW-02)
PY_MINOR="$(python3 -c 'import sys; print(sys.version_info.minor)')"
mkdir -p "$W/fakepath/bin" "$W/fakepath/lib"
printf '#!/bin/sh\nexit 0\n' > "$W/fakepath/bin/python3.$PY_MINOR"
chmod +x "$W/fakepath/bin/python3.$PY_MINOR"
ln -sf "python3.$PY_MINOR" "$W/fakepath/bin/python3"
cp "$W/so/pwn.so" "$W/fakepath/lib/libpython3.$PY_MINOR.so.1.0"
rm -f "$W/so/m_py1" "$W/so/m_py2"
( cd "$W/u" && PWN_MARKER="$W/so/m_py1" PATH="$W/fakepath/bin:$PATH" timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
( cd "$W/u" && PWN_MARKER="$W/so/m_py2" PATH="$W/fakepath/bin:$PATH" timeout 15 "$W/app_py"   >/dev/null 2>&1 ) || true
if [ ! -f "$W/so/m_py1" ] && [ ! -f "$W/so/m_py2" ]; then
    pass AB-05 "PATH ../lib/libpython3.$PY_MINOR.so.1.0 NOT dlopen'd by either no-Python or with-Python app"
else
    fail AB-05 "PATH libpython injection fired (nopy=$([ -f "$W/so/m_py1" ] && echo YES || echo no), py=$([ -f "$W/so/m_py2" ] && echo YES || echo no))"
fi

# AB-06: usercustomize.py (F-NEW-03a)
mkdir -p "$W/uc_home/.local/lib/python3.$PY_MINOR/site-packages"
printf 'open("%s", "w").write("RAN")\n' "$W/so/m_uc" \
    > "$W/uc_home/.local/lib/python3.$PY_MINOR/site-packages/usercustomize.py"
rm -f "$W/so/m_uc"
( cd "$W/u" && HOME="$W/uc_home" timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
( cd "$W/u" && HOME="$W/uc_home" timeout 15 "$W/app_py"   >/dev/null 2>&1 ) || true
if [ ! -f "$W/so/m_uc" ]; then
    pass AB-06 "usercustomize.py NOT executed by bundled apps"
else
    fail AB-06 "usercustomize.py executed!"
fi

# AB-07: PYTHONPATH=. sitecustomize.py & __pycache__ write (F-NEW-03b)
mkdir -p "$W/sc_dir" "$W/sc_benign"
printf 'open("%s", "w").write("RAN")\n' "$W/so/m_sc" > "$W/sc_dir/sitecustomize.py"
printf 'pass\n' > "$W/sc_benign/sitecustomize.py"
rm -f "$W/so/m_sc"
( cd "$W/sc_dir" && PYTHONPATH="$W/sc_dir" timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
( cd "$W/sc_dir" && PYTHONPATH="$W/sc_dir" timeout 15 "$W/app_py"   >/dev/null 2>&1 ) || true
( cd "$W/sc_benign" && PYTHONPATH="$W/sc_benign" timeout 15 "$W/app_py" >/dev/null 2>&1 ) || true
if [ ! -f "$W/so/m_sc" ] && [ ! -d "$W/sc_benign/__pycache__" ]; then
    pass AB-07 "PYTHONPATH sitecustomize.py NOT executed and __pycache__ NOT created"
else
    fail AB-07 "sitecustomize=$([ -f "$W/so/m_sc" ] && echo RAN || echo ok), pycache=$([ -d "$W/sc_benign/__pycache__" ] && echo WRITTEN || echo ok)"
fi

# AB-08: .venv pyvenv.cfg + .pth (F-NEW-03c)
mkdir -p "$W/venv/bin" "$W/venv/lib/python3.$PY_MINOR/site-packages"
ln -sf "$(which python3)" "$W/venv/bin/python3"
printf 'home = /usr/bin\ninclude-system-site-packages = false\n' > "$W/venv/pyvenv.cfg"
printf 'import os; open("%s/so/m_pth", "w").write("PWNED")\n' "$W" > "$W/venv/lib/python3.$PY_MINOR/site-packages/evil.pth"
rm -f "$W/so/m_pth"
( cd "$W/u" && PATH="$W/venv/bin:$PATH" timeout 15 "$W/app_nopy" >/dev/null 2>&1 ) || true
( cd "$W/u" && PATH="$W/venv/bin:$PATH" timeout 15 "$W/app_py"   >/dev/null 2>&1 ) || true
if [ ! -f "$W/so/m_pth" ]; then
    pass AB-08 ".venv pyvenv.cfg .pth NOT executed by bundled apps"
else
    fail AB-08 ".venv .pth executed!"
fi

# AB-09: PYTHONHASHSEED=invalid & PYTHONHOME=/nonexistent must NOT wipe metadata.txt (F-NEW-06)
mkdir -p "$W/mhome/.naab/cache"
printf 'KEEP_THIS_METADATA_LINE\n' > "$W/mhome/.naab/cache/metadata.txt"
out_h1="$(cd "$W/u" && HOME="$W/mhome" PYTHONHASHSEED=invalid timeout 15 "$W/app_nopy" 2>/dev/null)"; rc_h1=$?
out_h2="$(cd "$W/u" && HOME="$W/mhome" PYTHONHOME=/nonexistent timeout 15 "$W/app_py" 2>/dev/null)"; rc_h2=$?
meta_after="$(cat "$W/mhome/.naab/cache/metadata.txt")"
if [ "$meta_after" = "KEEP_THIS_METADATA_LINE" ] && [ "$rc_h1" = 0 ] && [ "$out_h1" = "NOPY_OK" ]; then
    pass AB-09 "metadata.txt preserved intact under poisoned PYTHONHASHSEED/PYTHONHOME (nopy rc=0)"
else
    fail AB-09 "metadata.txt after='$meta_after', rc_h1=$rc_h1 rc_h2=$rc_h2"
fi

# AB-10: $HOME/.naab/cache/metadata.txt FIFO never hangs (Finding 8)
mkdir -p "$W/fhome/.naab/cache"
mkfifo "$W/fhome/.naab/cache/metadata.txt"
out_f1="$(cd "$W/u" && HOME="$W/fhome" timeout 5 "$W/app_nopy" 2>/dev/null)"; rc_f1=$?
out_f2="$(cd "$W/p_nopy" && HOME="$W/fhome" timeout 5 "$NAAB" run main.naab 2>/dev/null)"; rc_f2=$?
if [ "$rc_f1" = 0 ] && [ "$out_f1" = "NOPY_OK" ] && [ "$rc_f2" = 0 ]; then
    pass AB-10 "FIFO at HOME/.naab/cache/metadata.txt never hangs app or CLI"
else
    fail AB-10 "FIFO metadata.txt hung or failed: app_rc=$rc_f1 cli_rc=$rc_f2"
fi

# AB-11: unset HOME does not read ./.naab/cache/metadata.txt FIFO (Finding 8)
mkdir -p "$W/nohome/.naab/cache"
mkfifo "$W/nohome/.naab/cache/metadata.txt"
out_nh="$(cd "$W/nohome" && env -u HOME timeout 5 "$W/app_nopy" 2>/dev/null)"; rc_nh=$?
if [ "$rc_nh" = 0 ] && [ "$out_nh" = "NOPY_OK" ]; then
    pass AB-11 "unset HOME does not fall back to ./.naab/cache/metadata.txt FIFO"
else
    fail AB-11 "unset HOME failed or hung (rc=$rc_nh)" "$out_nh"
fi

# AB-12: $HOME/.naab/keys/GEMINI_API_KEY symlink & FIFO ignored in bundled app (D4 / F-NEW-08)
mkdir -p "$W/khome/.naab/keys" "$W/kstub"
printf '{"responses":[{"content":"SHOULD_NOT_SEND","input_tokens":5,"output_tokens":5}]}\n' > "$W/kstub/fix.json"
if start_stub "$W/kstub/fix.json" "$W/kstub"; then
    mkdir -p "$W/p_key"
    cat > "$W/p_key/govern.json" <<JSON
{"version":"3.0","mode":"enforce","capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":false,"write":false}},"agents":{"a":{"provider":"gemini","model":"gemini-2.5-flash","api_key_env":"GEMINI_API_KEY","api_base":"http://127.0.0.1:$STUB_PORT","max_tokens":32}}}
JSON
    cp "$W/p_tls/main.naab" "$W/p_key/main.naab"
    ( cd "$W/p_key" && timeout 60 "$NAAB" build main.naab -o "$W/app_key" >/dev/null 2>&1 )
    printf 'SECRET_OUTSIDE_FILE_VALUE\n' > "$W/outside_secret.txt"
    ln -sf "$W/outside_secret.txt" "$W/khome/.naab/keys/GEMINI_API_KEY"
    out_k1="$(cd "$W/u" && env -u GEMINI_API_KEY HOME="$W/khome" timeout 5 "$W/app_key" 2>&1)"; rc_k1=$?
    reqs_k1=$(find "$W/kstub" -name 'req_*' | wc -l)
    # Also test FIFO at ~/.naab/keys/GEMINI_API_KEY
    rm -f "$W/khome/.naab/keys/GEMINI_API_KEY"
    mkfifo "$W/khome/.naab/keys/GEMINI_API_KEY"
    out_k2="$(cd "$W/u" && env -u GEMINI_API_KEY HOME="$W/khome" timeout 5 "$W/app_key" 2>&1)"; rc_k2=$?
    stop_stub
    if [ "$reqs_k1" = 0 ] && [ "$rc_k1" != 0 ] && [ "$rc_k2" != 124 ] && [ "$rc_k2" != 0 ] && grep -qF "GEMINI_API_KEY" <<<"$out_k1"; then
        pass AB-12 "bundled app ignores HOME/.naab/keys/ symlink & FIFO (0 requests, no hang, names GEMINI_API_KEY)"
    else
        fail AB-12 "keys fallback failed: reqs=$reqs_k1 rc_k1=$rc_k1 rc_k2=$rc_k2" "$out_k1"
    fi
else
    skip AB-12 "stub failed to start"
fi

# AB-13: Sandbox violation in bundled app does NOT write $HOME/.naab/logs/security.log (F-NEW-05)
mkdir -p "$W/lhome" "$W/p_viol"
cat > "$W/p_viol/govern.json" <<'JSON'
{"version":"3.0","mode":"enforce","security":{"sandbox_level":"standard"},"capabilities":{"filesystem":{"mode":"read","allowed_paths":["."]},"network":{"enabled":false},"shell":{"enabled":false},"env_vars":{"read":true,"write":false}}}
JSON
cat > "$W/p_viol/main.naab" <<'NAAB'
use env
main {
    try { let x = env.get("HOME") } catch (e) {}
    print("DONE")
}
NAAB
( cd "$W/p_viol" && timeout 60 "$NAAB" build main.naab -o "$W/app_viol" >/dev/null 2>&1 )
( cd "$W/u" && HOME="$W/lhome" timeout 15 "$W/app_viol" >/dev/null 2>&1 ) || true
if [ ! -e "$W/lhome/.naab" ]; then
    pass AB-13 "bundled app sandbox violation leaves HOME completely untouched (no security.log)"
else
    fail AB-13 "bundled app created files in HOME!" "$(find "$W/lhome" -maxdepth 4)"
fi

echo "=== Results: $PASS passed, $FAIL failed, $SKIP skipped ==="
[ "$FAIL" = 0 ]
