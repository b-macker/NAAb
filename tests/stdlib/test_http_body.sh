#!/usr/bin/env bash
# ============================================================
# test_http_body.sh -- what http.post, put and patch put on the wire (A352)
#
# A dictionary or a list was sent as the text print() shows, whose strings have
# no quotes: {"a": "b"} went out as {"a": b} with Content-Type application/json.
# It is now sent as json.stringify() writes it; a string is sent as it is.
#
# The module refuses loopback and private addresses, so no local server can
# receive its requests. The wire arms run in a network namespace of their own
# whose loopback interface also has a public address (nothing leaves the
# machine); where the system allows no such namespace they are UNMEASURABLE,
# and tests/unit/http_body_test.cpp pins the text itself on every platform.
#
#   HB-00p CONTROL: naab-lang runs a program, namespace or not
#   HB-00  CONTROL: the server in the namespace answers http.get, and a string
#          body arrives byte for byte (passes on the old build too)
#   HB-01  post, put, patch: a dictionary arrives as JSON that parses back to it,
#          strings quoted, nested values included
#   HB-02  a list arrives as a JSON array
#   HB-03  a dictionary's body equals json.stringify of it
#   HB-04  the content type is JSON by default, and the caller's when given
#
# KILL TABLE (observed 2026-12-23, each mutant in one build):
#   containers sent as toString()                     HB-01 (all three) HB-02 HB-03
#   post / put / patch alone sent as toString()       HB-01 post, HB-02, HB-03 / HB-01 put / HB-01 patch
#   every value sent as JSON                          HB-00 HB-03
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB:-$(cd "$SCRIPT_DIR/../.." && pwd)/build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
[ -x "$NAAB" ] || { echo "FAIL: $NAAB not built"; exit 1; }
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
cd "$W" || exit 1
PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS: $1"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL: $1"; sed 's/^/        /' <<<"${2:-}" | head -12; }
skip() { SKIP=$((SKIP+1)); echo "  UNMEASURABLE: $1"; }

echo 'main { print("PLAIN") }' > plain.naab
if [ "$(timeout 30 "$NAAB" plain.naab --no-governance 2>/dev/null | tr -d '\r' | tail -1)" = PLAIN ]; then ok "HB-00p control: a program runs"
else bad "HB-00p control: naab-lang runs nothing here"; fi

ADDR=93.184.216.34
# The address is set by ioctl, so that no `ip` command is needed.
cat > net.py <<'E'
import fcntl, socket, struct, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
def req(name, rest): return struct.pack("16s", name.encode()) + rest
def up(name):
    flags = struct.unpack("16sH", fcntl.ioctl(s, 0x8913, req(name, b"\0" * 24))[:18])[1]
    fcntl.ioctl(s, 0x8914, req(name, struct.pack("H22x", flags | 1)))
up("lo")
fcntl.ioctl(s, 0x8916, req("lo:1", struct.pack("HH4s8x", socket.AF_INET, 0, socket.inet_aton(sys.argv[1])) + b"\0" * 8))
up("lo:1")
E
if ! command -v python3 >/dev/null || ! unshare -rn python3 net.py "$ADDR" 2>/dev/null; then
    skip "HB-00..HB-04: no private network namespace here (unshare and python3 are needed)"
    echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"; [ "$FAIL" -eq 0 ]; exit
fi
echo '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "capabilities": {"network": {"enabled": true}}}' > govern.json
cat > server.py <<'E'
import http.server, json
class H(http.server.BaseHTTPRequestHandler):
    def do(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        with open("requests.log", "ab") as f:
            f.write(json.dumps({"method": self.command, "path": self.path,
                                "type": self.headers.get("Content-Type", ""),
                                "body": body.decode("latin-1")}).encode("ascii") + b"\n")
        self.send_response(200); self.send_header("Content-Length", "4"); self.end_headers()
        self.wfile.write(b"pong")
    do_GET = do_POST = do_PUT = do_PATCH = do
    def log_message(self, *a): pass
s = http.server.HTTPServer(("0.0.0.0", 8080), H)
open("ready", "w").close()
s.serve_forever()
E
cat > prog.naab <<E
use http
use json
main {
  let u = "http://$ADDR:8080"
  print("GET=" + http.get(u + "/get").body)
  http.post(u + "/string", "{\"raw\":  1} as it is")
  let d = {"name": "tea", "n": 2, "on": true, "none": null, "tags": ["new", "a \"b\""], "in": {"x": 1.5}}
  http.post(u + "/post", d)
  http.put(u + "/put", d)
  http.patch(u + "/patch", d)
  http.post(u + "/list", ["a", 1])
  http.post(u + "/stringify", json.stringify(d))
  http.post(u + "/own", d, {"Content-Type": "application/vnd.x+json"})
  print("DONE")
}
E
export NAAB
out="$(env -u http_proxy -u https_proxy -u all_proxy -u HTTP_PROXY -u HTTPS_PROXY -u ALL_PROXY \
  timeout 60 unshare -rn sh -c '
    python3 net.py '"$ADDR"'
    python3 server.py & srv=$!
    i=0; while [ ! -e ready ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
    "$NAAB" run --allow-network prog.naab; kill $srv' 2>&1)"
if ! grep -qx 'GET=pong' <<<"$out"; then
    skip "HB-00..HB-04: http.get does not reach the server in the namespace: $(tail -3 <<<"$out")"
    echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"; [ "$FAIL" -eq 0 ]; exit
fi
cat > judge.py <<'E'
import json, sys
R = {}
for line in open("requests.log", "rb"):
    r = json.loads(line); R[r["path"]] = r
D = {"name": "tea", "n": 2, "on": True, "none": None, "tags": ["new", 'a "b"'], "in": {"x": 1.5}}
def parses(p, want):
    try: return json.loads(R[p]["body"]) == want
    except Exception: return False
def arm(name, good, path):
    sys.stdout.buffer.write(("%s\t%s\t%s\n" % ("ok" if good else "bad", name, R.get(path))).encode("ascii", "replace"))
arm("HB-00 a string arrives as it is", R.get("/string", {}).get("body") == '{"raw":  1} as it is', "/string")
for m in ("post", "put", "patch"):
    arm("HB-01 %s sends a dictionary as JSON" % m, parses("/" + m, D) and R["/" + m]["method"] == m.upper(), "/" + m)
arm("HB-02 a list is a JSON array", parses("/list", ["a", 1]), "/list")
arm("HB-03 the body is json.stringify's", "/post" in R and R["/post"]["body"] == R.get("/stringify", {}).get("body"), "/post")
arm("HB-04 content types", R.get("/post", {}).get("type") == "application/json" and R.get("/own", {}).get("type") == "application/vnd.x+json", "/own")
E
n=0
while IFS=$'\t' read -r v name detail; do
    n=$((n+1)); if [ "$v" = ok ]; then ok "$name"; else bad "$name" "$detail"; fi
done < <(python3 judge.py | tr -d '\r')
[ "$n" -eq 7 ] || bad "HB: the judge reported $n of 7 arms" "$out"

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
