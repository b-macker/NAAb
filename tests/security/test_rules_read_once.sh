#!/usr/bin/env bash
# ============================================================
# test_rules_read_once.sh -- the rules a run loads are the rules whose signature
# was checked (A372)
#
# THE FAILURE THIS CATCHES
#
# Loading a config read each file of its extends chain once to parse it and
# again to check its signature. Whoever could swap the file between the two
# reads ran rules nobody signed, with the trusted key installed. Observed on
# d3c71810: with two texts renamed over govern.json in a loop, 22 of 150 runs
# printed a variable the signed rules block.
#
# The probe is a named pipe in the file's place: a feeder hands out one text per
# open, so which text each read gets is chosen here and no timing is involved.
# The signed text blocks a variable; the altered text is the same config
# without that rule. The program prints the variable when it is allowed to.
#
#   RO-00  CONTROL: the signed text on every read refuses the variable (3), and
#          the altered text on every read is an INTEGRITY BLOCK (3)
#   RO-01  govern.json: altered on the parse, signed on every later read.
#          Refused at the signature; the variable is not printed
#   RO-02  the same for a file it extends
#   RO-03  the same for a mid-run reload: rejected at the signature, not applied
#   RO-03c CONTROL: the changed text, signed, is applied by the same reload
#   RO-04  a govern.json that is a link to an endless device is refused, below
#          1000 MB of memory
#   RO-05  a folder given as the program is an error; it used to run as an empty
#          program and end in "Governance: PASS"
#
# The reader itself, on every platform: tests/unit/project_files_test.cpp.
#
# Kill table (each mutant built and run, 2026-12-26):
#   a load reads the file again for each question    RO-01 RO-02
#   a reload does                                    RO-03
#   a parent is parsed from a read of its own        RO-02
#   no limit on a rules file                         RO-04 (2080 MB, against 159)
#   the read error of a folder dropped               RO-05
#   a file that was not there looked for again       project_files_test.cpp only
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
NAAB="${NAAB:-$REPO/build/naab-lang}"
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | tail -8 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }
finish() {
    echo ""
    echo "  Total: $((PASS+FAIL+UNM)) | Pass: $PASS | Fail: $FAIL | Skip: $UNM"
    [ "$FAIL" -eq 0 ]; exit
}

echo "=== the rules that run are the rules that were signed (A372) ==="
if [ ! -x "$NAAB" ] && [ ! -x "$NAAB.exe" ]; then fail RO-00 "naab-lang not built"; finish; fi

W="$(mktemp -d)"
FEEDERS="$W/feeders"; : > "$FEEDERS"
stop_feeders() { while read -r p; do kill "$p" 2>/dev/null; done < "$FEEDERS"; : > "$FEEDERS"; }
cleanup() { stop_feeders; rm -rf "$W"; }
trap cleanup EXIT

source "$REPO/tests/helpers/trust_setup.sh"
export HOME="$W/home"; mkdir -p "$HOME"
export NAAB_TRUST_STORE_DIR="$W/store"

# --- RO-05 needs no pipe and no key -----------------------------------------
mkdir -p "$W/f/dir.naab"
echo '{"version":"3.0","mode":"enforce"}' > "$W/f/govern.json"
echo 'main { print("RAN") }' > "$W/f/ok.naab"
OK="$("$NAAB" "$W/f/ok.naab" 2>&1)"; OKRC=$?
OUT="$("$NAAB" "$W/f/dir.naab" 2>&1)"; RC=$?
if [ "$OKRC" -ne 0 ] || ! grep -q RAN <<<"$OK"; then fail RO-05 "the control program did not run (rc=$OKRC)" "$OK"
elif [ "$RC" -ne 0 ] && grep -qE "Failed to (read|open) file" <<<"$OUT" && ! grep -q "Governance: PASS" <<<"$OUT"; then
    pass RO-05 "a folder given as the program is an error (rc=$RC); a file beside it runs"
else fail RO-05 "a folder must not run as an empty program (rc=$RC)" "$OUT"; fi

if ! mkfifo "$W/probe" 2>/dev/null || [ -n "${WINDIR:-}" ]; then
    for a in RO-00 RO-01 RO-02 RO-03 RO-03c RO-04; do
        unm "$a" "no named pipes a native program can open here; tests/unit/project_files_test.cpp measures the reader"
    done
    finish
fi

export NAAB_SIGNING_KEY="$W/key"
"$NAAB" --keygen "$W/key" >/dev/null 2>&1
"$NAAB" --trust-key "$W/key.pub" >/dev/null 2>&1
export RO_SECRET="s3cret-value"

# feeder.py PIPE LOG TEXT... : the Nth open of PIPE gets the Nth text; the last
# one is repeated. LOG gets one line per text handed out.
cat > "$W/feeder.py" <<'PY'
import os, sys, time
pipe, log, texts = sys.argv[1], sys.argv[2], sys.argv[3:]
n = 0
while True:
    with open(pipe, "wb") as f:                 # waits until somebody reads
        text = texts[min(n, len(texts) - 1)]
        n += 1
        # Before the text: the run may end, and this with it, right after its
        # last read, and RO-03 counts the reads.
        with open(log, "a") as l:
            l.write("%d %s\n" % (n, os.path.basename(text)))
        with open(text, "rb") as t:
            f.write(t.read())
    time.sleep(0.05)                            # let the reader see the end
PY

E='"security":{"sandbox_level":"elevated"}'
BLOCK='"capabilities":{"env_vars":{"blocked_read":["RO_SECRET"]}}'
sign() { "$NAAB" --sign-governance "$1" >/dev/null 2>&1; }
# run_fed DIR PIPE TEXT... -> OUT, RC, SERVED
run_fed() {
    local dir="$1" pipe="$2"; shift 2
    rm -f "$pipe" "$W/served"; mkfifo "$pipe"; : > "$W/served"
    python3 "$W/feeder.py" "$pipe" "$W/served" "$@" & echo $! >> "$FEEDERS"
    OUT="$(timeout 60 "$NAAB" "$dir/p.naab" 2>&1)"; RC=$?
    stop_feeders; wait 2>/dev/null
    SERVED="$(cat "$W/served")"
}
leaked()  { grep -q "GOT $RO_SECRET" <<<"$OUT"; }
blocked() { grep -q "INTEGRITY BLOCK" <<<"$OUT"; }

# --- govern.json ------------------------------------------------------------
D="$W/a"; mkdir -p "$D"
echo 'main { print("GOT " + env.get("RO_SECRET")) }' > "$D/p.naab"
echo "{\"version\":\"3.0\",\"mode\":\"enforce\",$E,$BLOCK}" > "$W/signed"
echo "{\"version\":\"3.0\",\"mode\":\"enforce\",$E}" > "$W/altered"
cp "$W/signed" "$D/govern.json"; sign "$D/govern.json"
if [ ! -s "$D/govern.json.sig" ]; then fail RO-00 "the fixture was not signed"; finish; fi

run_fed "$D" "$D/govern.json" "$W/signed"
A_RC=$RC; A_OUT="$OUT"; A_OK=0
[ "$RC" -eq 3 ] && ! leaked && grep -q "blocked_read" <<<"$OUT" && A_OK=1
run_fed "$D" "$D/govern.json" "$W/altered"
if [ "$A_OK" = 1 ] && [ "$RC" -eq 3 ] && blocked && ! leaked && [ -n "$SERVED" ]; then
    pass RO-00 "through the pipe, the signed text blocks the variable and the altered text is refused"
else fail RO-00 "the controls do not hold (signed rc=$A_RC, altered rc=$RC)" "$A_OUT
$OUT"; fi

# The 7th read is the parse of the reload the pipe's own timestamp causes in a
# build that reads the file again for each question; one that reads it once is
# refused at the first.
S="$W/signed"
run_fed "$D" "$D/govern.json" "$W/altered" "$S" "$S" "$S" "$S" "$S" "$W/altered" "$S"
if [ "$RC" -eq 3 ] && blocked && ! leaked; then
    pass RO-01 "rules altered on the parse only are refused at the signature"
else fail RO-01 "unsigned rules were installed (rc=$RC)" "$OUT
$SERVED"; fi

# --- a file it extends ------------------------------------------------------
D="$W/b"; mkdir -p "$D"; cp "$W/a/p.naab" "$D/"
echo "{\"version\":\"3.0\",\"mode\":\"enforce\",\"extends\":\"./base.json\",$E}" > "$D/govern.json"
cp "$W/signed" "$D/base.json"; sign "$D/base.json"; sign "$D/govern.json"
run_fed "$D" "$D/base.json" "$W/signed"
C_RC=$RC; C_OUT="$OUT"; C_OK=0; [ "$RC" -eq 3 ] && ! leaked && grep -q "blocked_read" <<<"$OUT" && C_OK=1
run_fed "$D" "$D/base.json" "$W/altered" "$S" "$S" "$S" "$W/altered" "$S"
if [ "$C_OK" != 1 ]; then fail RO-02 "CONTROL: the parent's signed rule did not hold (rc=$C_RC)" "$C_OUT"
elif [ "$RC" -eq 3 ] && blocked && ! leaked; then
    pass RO-02 "a parent altered on its parse only is refused at the signature"
else fail RO-02 "unsigned parent rules were installed (rc=$RC)" "$OUT
$SERVED"; fi

# --- a mid-run reload -------------------------------------------------------
# The change is one the ratchet accepts (another blocked name), so only the
# signature can stop it.
D="$W/c"; mkdir -p "$D"
printf '%s\n' 'main {' '  let a = <<python' '1' '>>' '  print("END")' '}' > "$D/p.naab"
echo "{\"version\":\"3.0\",\"mode\":\"enforce\",$E,\"capabilities\":{\"env_vars\":{\"blocked_read\":[\"RO_SECRET\",\"RO_OTHER\"]}}}" > "$W/tighter"
cp "$W/signed" "$D/govern.json"; sign "$D/govern.json"
# reads of the startup load and of the CLI after it, counted here so the arm
# does not depend on how many there are
run_fed "$D" "$D/govern.json" "$W/signed"
START=$(python3 - "$W/served" <<'PY'
import sys
print(len(open(sys.argv[1]).read().split("\n")) - 1)
PY
)
RELOADS=$(grep -c "reload" <<<"$OUT")
if [ "$RC" -ne 0 ] || ! grep -q END <<<"$OUT"; then
    unm RO-03 "the program with a python block does not run here (rc=$RC)"
    unm RO-03c "the program with a python block does not run here"
else
    # Try the altered text on each single read after the first: whichever one is
    # the reload's parse, no run may apply it.
    applied=""; rejected=0
    for k in $(seq 2 "$START"); do
        seqn=(); for i in $(seq 1 "$START"); do [ "$i" = "$k" ] && seqn+=("$W/tighter") || seqn+=("$S"); done
        run_fed "$D" "$D/govern.json" "${seqn[@]}" "$S"
        if grep -qE "reloaded mid-run: [1-9]" <<<"$OUT"; then applied="$applied $k"; fi
        grep -q "Reload rejected: signature" <<<"$OUT" && rejected=$((rejected+1))
    done
    if [ -z "$applied" ] && [ "$rejected" -ge 1 ]; then
        pass RO-03 "an altered text on any one read is never applied by a reload ($rejected of $((START-1)) positions reached the reload and were rejected)"
    else fail RO-03 "a reload applied a text whose signature was checked over another (read(s):$applied; rejected=$rejected)" "$OUT"; fi

    cp "$D/govern.json.sig" "$W/keep.sig"
    rm -f "$D/govern.json"; cp "$W/tighter" "$D/govern.json"; sign "$D/govern.json"
    TS="$(cat "$D/govern.json.sig")"
    # both texts under a signature that fits: signed first, then the signed change
    cp "$W/signed" "$D/govern.json"; cp "$W/keep.sig" "$D/govern.json.sig"
    printf '%s\n' 'main {' '  let a = <<python' 'import time; open("'"$D"'/q/go","w").close(); time.sleep(1.5); 1' '>>' \
        '  let b = <<python' '2' '>>' '  print("END")' '}' > "$D/q.naab"
    mkdir -p "$D/q"    # the program may not create a file beside govern.json
    ( for _ in $(seq 1 200); do [ -e "$D/q/go" ] && break; sleep 0.05; done
      printf '%s' "$TS" > "$D/.s"; cp "$W/tighter" "$D/.g"; mv "$D/.s" "$D/govern.json.sig"; mv "$D/.g" "$D/govern.json" ) &
    OUT="$(timeout 60 "$NAAB" "$D/q.naab" 2>&1)"; RC=$?; wait 2>/dev/null
    if grep -qE "reloaded mid-run: [1-9]" <<<"$OUT"; then pass RO-03c "the same change, signed, is applied"
    elif [ ! -e "$D/q/go" ]; then unm RO-03c "embedded Python cannot write the marker here"
    else fail RO-03c "CONTROL: a signed change must be applied (rc=$RC)" "$OUT"; fi
fi

# --- an endless device ------------------------------------------------------
# The peak memory is the measurement: without the limit the read ends only where
# memory does, and that ends in a refusal too.
D="$W/d"; mkdir -p "$D"; echo 'main { print("RAN") }' > "$D/p.naab"; ln -s /dev/zero "$D/govern.json"
unset NAAB_SIGNING_KEY; export NAAB_TRUST_STORE_DIR="$W/none"
cat > "$W/peak.py" <<'PY'
import resource, subprocess, sys
def cap():
    resource.setrlimit(resource.RLIMIT_AS, (4 << 30, 4 << 30))
r = subprocess.run(sys.argv[1:3], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                   stderr=subprocess.STDOUT, timeout=60, preexec_fn=cap)
sys.stdout.buffer.write(r.stdout)
sys.stdout.flush()
peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss      # KB; bytes on macOS
print("\nrc=%d peak_mb=%d" % (r.returncode, peak // (1 << 20 if sys.platform == "darwin" else 1 << 10)))
PY
OUT="$(python3 "$W/peak.py" "$NAAB" "$D/p.naab" 2>&1)"
RC="$(sed -n 's/^rc=\([-0-9]*\) .*/\1/p' <<<"$OUT")"; PEAK="$(sed -n 's/^rc=.* peak_mb=//p' <<<"$OUT")"
if [ "$RC" = 4 ] && [ "${PEAK:-99999}" -lt 1000 ] && ! grep -q "^RAN" <<<"$OUT"; then
    pass RO-04 "a govern.json that never ends is refused (rc=4) with $PEAK MB at most"
else fail RO-04 "expected a refusal below 1000 MB, not rc=${RC:-none} at ${PEAK:-?} MB" "$OUT"; fi

finish
