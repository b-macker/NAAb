#!/usr/bin/env bash
# Starting where the user cannot look or write (the playbook's X11, X13).
# Both ended the process in SIGABRT (exit 134) before any program ran: the
# manifest search used the throwing form of exists(), and the C++ executor made
# its cache directory in its constructor -- at every start, `--version`
# included -- falling back to the working directory outside any handler, and
# reporting the first failure on the program's stdout.
#
#   SU-01  a program started from a directory the user cannot look into runs;
#          SU-01c control: from an ordinary directory
#   SU-02  --version with an unwritable home and working directory: exit 0
#   SU-03  with an unwritable home, a run that compiles no C++ prints nothing of
#          its own on stdout and leaves no .cpp_cache in the working directory
#   SU-04  a C++ block caches its binary in the home directory; SU-04f with a
#          home it cannot write the block still runs, and says so on stderr
#          alone (it failed after compiling, on both builds this suite was
#          first run against); SU-04n nor does it need the working directory
#   (CppExecutor's own cache, for `use BLOCK-...` libraries: unit tests,
#   cpp_executor_test.cpp CppCacheDirectory)
#
# Kill table (observed 2026-12-22: each mutant alone, switched on in one scratch
# build of the engine by an environment variable, and this suite run; with none
# switched on the suite passes):
#   the manifest search throws where it cannot look        01
#   the compiled-binary cache throws, not reports          04f 04n
# Red first (observed, master 447b4676): 5 arms fail; both controls pass.
#
# Run as an unprivileged user; as root the arms run through setpriv as nobody.
# Usage: test_startup_unwritable.sh [naab-lang]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NAAB="${1:-$ROOT/build/naab-lang}"; NAAB="$(cd "$(dirname "$NAAB")" && pwd)/$(basename "$NAAB")"
source "$ROOT/tests/helpers/trust_setup.sh"; isolate_trust_store
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
unm()  { UNM=$((UNM+1)); echo "  UNMEASURABLE [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && head -6 <<<"$3" | sed 's/^/       -> /'; }
finish() { echo; echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"; [ "$FAIL" = 0 ]; exit; }
[ -x "$NAAB" ] || { echo "UNMEASURABLE: not built: $NAAB"; exit 1; }

AS=()
if [ "$(id -u)" = 0 ]; then
    if setpriv --reuid=65534 --regid=65534 --clear-groups true 2>/dev/null; then AS=(setpriv --reuid=65534 --regid=65534 --clear-groups)
    else unm SU "root, and no setpriv to drop to an ordinary user"; finish; fi
fi
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_su_XXXXXX"); chmod 755 "$W"
# A root run's own TMPDIR (the parallel runner's) can be closed to that user.
if ! "${AS[@]}" test -x "$W/."; then rm -rf "$W"; W=$(mktemp -d /tmp/naab_su_XXXXXX); chmod 755 "$W"; fi
trap 'chmod -R u+rwx "$W" 2>/dev/null; rm -rf "$W"' EXIT
mkdir -p "$W/proj" "$W/shut" "$W/ro" "$W/home" "$W/cwd" "$W/tmp"; chmod 777 "$W/home" "$W/cwd" "$W/tmp"
printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},"capabilities":{"shell":{"enabled":true}}}\n' > "$W/proj/govern.json"
printf 'main {\n    print("SU_RAN")\n}\n' > "$W/proj/p.naab"
printf 'main {\n    let r = <<cpp\n#include <iostream>\nint main() { std::cout << "CPP_RAN"; }\n>>\n    print("R=" + r)\n}\n' > "$W/proj/c.naab"
printf 'main {\n    let r = <<cpp\n#include <iostream>\nint main() { std::cout << "CPP_TWO"; }\n>>\n    print("R=" + r)\n}\n' > "$W/proj/c2.naab"
chmod -R a+rX "$W/proj"; chmod 555 "$W/ro"
# go CWD HOME ARGS... -> RC, OUT (stdout), ERR (stderr). Enters CWD first and
# only then shuts it when it is $W/shut: a shut directory cannot be entered.
go() { local cwd=$1 home=$2; shift 2; RC=0
    ( cd "$cwd" && { [ "$cwd" = "$W/shut" ] && chmod 000 .; true; } &&
      exec env HOME="$home" TMPDIR="$W/tmp" "${AS[@]}" "$NAAB" "$@" ) > "$W/out" 2> "$W/err" || RC=$?
    [ "$cwd" = "$W/shut" ] && chmod 755 "$W/shut"
    OUT=$(tr -d '\r' < "$W/out"); ERR=$(tr -d '\r' < "$W/err"); }

go "$W/proj" "$W/home" "$W/proj/p.naab"
if [ "$RC" != 0 ] || ! grep -qx SU_RAN <<<"$OUT"; then unm SU "the program does not run as this user at all (rc=$RC): $(head -2 <<<"$ERR")"; finish; fi
pass SU-01c "from an ordinary directory the program runs"
# The arms rest on permissions that bind this user; on Windows they do not.
if "${AS[@]}" touch "$W/ro/probe" 2>/dev/null; then unm SU "this user can write a directory made read-only"; finish; fi
go "$W/shut" "$W/home" "$W/proj/p.naab"
if [ "$RC" = 0 ] && grep -qx SU_RAN <<<"$OUT"; then pass SU-01 "from a directory it cannot look into, the program runs"
else fail SU-01 "started from a directory it cannot look into (rc=$RC)" "$ERR"; fi
go "$W/ro" "$W/ro" --version
if [ "$RC" = 0 ] && grep -q '^naab-lang [0-9]' <<<"$OUT"; then pass SU-02 "--version needs nowhere to write"
else fail SU-02 "--version with nowhere to write (rc=$RC)" "$ERR"; fi
go "$W/cwd" "$W/ro" --version
if [ "$RC" = 0 ] && [ "$(wc -l <<<"$OUT")" = 1 ] && [ ! -e "$W/cwd/.cpp_cache" ]; then pass SU-03 "nothing extra on stdout, nothing left behind"
else fail SU-03 "stray output or a stray .cpp_cache (rc=$RC, left: $(ls -A "$W/cwd"))" "$OUT"; fi

# The C++ arms need a compiler this user can run.
go "$W/cwd" "$W/home" "$W/proj/c.naab"
if [ "$RC" != 0 ] || ! grep -qF "R=CPP_RAN" <<<"$OUT"; then unm SU-04 "no C++ block runs as this user (rc=$RC)"; finish; fi
if [ -d "$W/home/.naab_cpp_cache" ] || [ -d "$W/home/.naab" ]; then pass SU-04 "a C++ block runs with its cache in the home directory"
else fail SU-04 "no cache was made in the home directory" "$(ls -A "$W/home")"; fi
go "$W/cwd" "$W/ro" "$W/proj/c2.naab"
if [ "$RC" = 0 ] && [ "$OUT" = "R=CPP_TWO" ] && grep -qF "was not kept" <<<"$ERR"; then pass SU-04f "with an unwritable home a C++ block still runs"
else fail SU-04f "with an unwritable home a C++ block did not run (rc=$RC)" "$ERR"; fi
go "$W/ro" "$W/ro" "$W/proj/c2.naab"
if [ "$RC" = 0 ] && [ "$OUT" = "R=CPP_TWO" ]; then pass SU-04n "nor is a writable working directory needed"
else fail SU-04n "with a home and working directory it cannot write, a C++ block did not run (rc=$RC)" "$ERR"; fi
finish
