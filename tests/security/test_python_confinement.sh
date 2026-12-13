#!/usr/bin/env bash
# ============================================================
# Embedded Python on a Landlock-confined thread (Bundle 24 PR 4).
#
# Under mode: enforce on a kernel with Landlock, a <<python>> block runs on
# its caller's confined partner thread (decision 17), restricted with the
# ruleset a child the program starts gets (decision 19), granted nothing under
# /proc (decision 21) and no execute right unless the program may start
# processes; a caller whose ruleset changes gets a new partner (decision 22);
# at Landlock's 16-layer limit the block is refused (decision 20). The audit
# hook also refuses /proc/<id>/mem and environ by path (A269), asks the
# filesystem gate (decision 23, A270) and, under confinement, refuses native
# code the program chooses (decision 18). An object NAAb cannot convert keeps
# its text only on the confined thread (A271).
#
# Every Landlock arm has its control under tools/oscage/no_landlock.py, which
# removes Landlock from the process: there the same probe reads what the hook
# alone cannot stop (PINNED, the records' remaining halves). A kernel without
# Landlock reads UNMEASURABLE for the Landlock side; only a FAIL exits 1.
#
#   Thread identity (A291): on Linux a block is "on the main thread" when its
#          native thread id is the process id. threading.main_thread() is the
#          thread that first imported threading on CPython 3.12 and older, and
#          the first import happens on the confined thread, so that probe read
#          the partner as the main thread on 3.11/3.12 (observed here on 3.11.18;
#          CI builds against 3.14, where it is the interpreter's main thread).
#   PC-00  the block runs: reads data/, on a thread that is not the main one;
#          PC-00n without Landlock it runs on the main thread, as before
#   PC-01  os.open(..., dir_fd=) into vault/ refused by the OS (the open event
#          carries no dir_fd, A254); PC-01n PINNED without Landlock it reads
#   PC-02  nothing under /proc: listing it is refused by the OS; PC-02c the
#          same listing without Landlock works (the hook allows it)
#   PC-03  /proc/self/mem refused by path, with and without Landlock (A269);
#          the blocked_read value never appears
#   PC-04  environ through a /proc/self descriptor refused (A269);
#          PC-04n PINNED without Landlock the value is read
#   PC-05  with shell disabled, _posixsubprocess.fork_exec cannot exec
#          (no execute right, A249); PC-05n PINNED without Landlock it can;
#          PC-05c with shell enabled the exec works and the child still
#          cannot read vault/ (it inherits the domain)
#   PC-06  ctypes refused under confinement (decision 18); PC-06n without
#          Landlock it loads (the refusal follows confinement)
#   PC-07  an extension module copied outside the interpreter's install is
#          refused; PC-07c a module from the install still loads;
#          PC-07n without Landlock the copy loads
#   PC-08  a function granted no FS_WRITE cannot write through Python, with
#          and without Landlock (decision 23, A270); PC-08c main{} can, in a
#          block before the function's (decision 31: after it, it cannot)
#   PC-09  an object NAAb cannot convert is released on the confined thread,
#          its finalizer running there (A271); PC-09n without Landlock it is
#          released too, on the caller's thread (A271: it used to be kept by
#          an extra reference and never released)
#   PC-10  signal.signal raises ValueError (not the main thread);
#          PC-10n without Landlock a handler installs (the L9 vector)
#   PC-11  a file NAAb creates between two blocks is readable by the second
#          (the kept plan is re-checked against the directories it listed)
#   PC-12  a block time limit interrupts the confined thread (the caller's
#          timeout key reaches it)
#   PC-13  three concurrent async fns each run a block, each confined
#   PC-14  a thread the block starts keeps the domain; PC-14c it can write data/
#   PC-15  a new partner when the ruleset changes (another function scope),
#          the same one while it does not (decision 22); main's block after
#          the function's runs under the function's narrower ruleset, on its
#          partner (decision 31)
#   PC-16  under 16 inherited Landlock layers the block is refused, not run
#          unconfined; PC-16c under 15 it runs (decision 20)
#   PC-17  audit mode confines nothing: main thread, ctypes loads
#   PC-08r a role granted no FS_WRITE cannot write through Python, with and
#          without Landlock (A270); PC-08rc a role granted it can
#   PC-18  os.mkfifo in vault/ refused by the OS (no audit event);
#          PC-18c in data/ it works; PC-18s PINNED os.stat still reads a vault
#          file's metadata (no Landlock right); PC-18n PINNED without Landlock
#          the fifo is made
#   PC-19  an atexit handler never runs (no Py_Finalize), with and without
#          Landlock; the block's own write beside it is the control
#   PC-20  os.register_at_fork handlers do not run when NAAb forks a process;
#          PC-20c they do when Python forks (the control)
#   PC-21  a gc callback registered in a function granted no FS_WRITE cannot
#          write when main's later block triggers it, with and without
#          Landlock (A272, decision 31: narrowing sticks); PC-21c main's block
#          BEFORE the function's writes; PC-21s PINNED, decision 31's cost:
#          main's own write after it is refused too
#   PC-21f the callback's mkfifo (no audit event) is refused by the OS: the
#          confined thread's ruleset, not only the hook, is narrowed;
#          PC-21fn PINNED without Landlock it is made (as PC-18n)
#   PC-21a the narrower scope noted by an async fn's block (another thread)
#          narrows main's next block: its kept wider plan is not reused
#   PC-21r the same for a gc callback a tool registers while it runs for an
#          agent role granted no FS_WRITE (the role half of decision 31);
#          PC-21rc the same run with the role granted FS_WRITE writes
#   PC-21p a role that blocks ./data: the callback's write there is refused
#          (with and without Landlock), PC-21pf its mkfifo by the OS
#   PC-21q a role that blocks ./data/sub, with nothing else beside it: the
#          noted role's entry is in main's ruleset (mkfifo refused)
#   PC-22  os_confinement "required" without Landlock: a project that can run
#          embedded Python is refused at startup, exit 4, naming it (decision
#          24); PC-22p with python blocked it starts; PC-22c with Landlock the
#          block runs
#   PC-23  the load line and decision 3's notice name embedded Python blocks
#          in a shell-off, Python-only project; PC-23n without Landlock the
#          line says they are not confined
#   PC-24  decision 25, under 16 inherited layers: PC-24a auto -- the block is
#          refused at DETECT (caught by try, the run goes on, recorded as a
#          security.os_confinement RuleViolation); PC-24r required -- HARD, exit
#          3, no try catches it, recorded; PC-24c under 15 layers it runs and
#          nothing is refused
#   PC-25  decision 26: the notice names directories outside the project too;
#          PC-25c the project's own directory is named first
#
# Kill table (each mutant built and this suite run, 2026-12-06, ABI 7, root;
# observed: the arms it turned red, every other arm passed):
#   M1  runEmbeddedPython() always runs inline        PC-00 PC-01 PC-02 PC-04 PC-05
#                                                     PC-05c PC-06 PC-07 PC-09 PC-10
#                                                     PC-13 PC-14 PC-15 PC-16 PC-18
#   M2  no needs.deny /proc                           PC-02 PC-04
#   M3  no EXECUTE mask                               PC-05
#   M4  hook: no /proc mem/environ by-path refusal    PC-03 PC-03n
#   M5  hook: no filesystemGateDenial()               PC-08 PC-08n PC-08r PC-08rn
#                                                     PC-21n (its in-function write
#                                                     is no longer refused)
#   M6  hook: no native-code refusal                  PC-06 PC-07
#   M7  kept plan not re-checked (stamps ignored)     PC-11
#   M8  partner reused whatever the key               PC-08c PC-11 PC-15 PC-21 (main
#                                                     reuses the write-less partner)
#   M9  running owner not set on the partner          PC-12
#   M10 confined object kept by reference (A271)      PC-09
#   M11 partner start error ignored                   PC-16
#   M12 embeddedPythonReachable() always false        PC-23 PC-23n
#   M13 required ignored when Landlock is missing     PC-22 (before decision 24)
# Decisions 24-26 (2026-12-06, same machine; each mutant built in a worktree,
# both this suite and test_os_confinement.sh run):
#   M14 python refuse() not through the engine        PC-24a PC-24r
#   M15 adapter: no GovernanceHardError rethrow       PC-24r
#   M16 required does not count embedded Python       PC-22 (and OC-09p)
#   M17 notice names the project's directories only   PC-25
#   (K30/K31 in test_os_confinement.sh's table: the level always DETECT turns
#   PC-24r red, always HARD PC-24a)
# Decision 31 (A272, 2026-12-07, same machine; each mutant built in place and
# this suite run; M18-M21 and M23 before PC-21q was added, M22 after):
#   M18 notePythonScope() records nothing             PC-15 PC-21 PC-21f PC-21s PC-21n
#                                                     PC-21sn PC-21a PC-21r PC-21p
#                                                     PC-21pf PC-21rn PC-21pn
#   M19 the hook's path judged under this thread's role only   PC-21pn
#   M20 the hook's gate judged under this thread's scope only  PC-21n PC-21sn PC-21rn
#   M21 the confined thread's plan ignores the noted scopes    PC-15 PC-21f PC-21a PC-21pf
#   M22 the plan lists only this thread's role's paths         PC-21q
#   M23 the noted count left out of the plan's inputs          PC-21a
# Against master b04b6fe9's build: PC-15 PC-21 PC-21f PC-21s PC-21n PC-21sn
# PC-21a PC-21r PC-21p PC-21pf PC-21q PC-21rn PC-21pn FAIL, every control passes
# (PC-08c, PC-21c, PC-21fn, PC-21rc, ...): 61 of 74.
# Against master 410c9360's build: 26 of 53 arms FAIL, every control passes.
# Against master 21ee00bd's build: PC-22 PC-24a PC-24r PC-25 FAIL, every
# control passes (PC-22p PC-22c PC-24c PC-25c).
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB_OVERRIDE:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/landlock.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -10 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_pyconf_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT
[ -x "$NAAB" ] || { echo "UNMEASURABLE: naab-lang not built at $NAAB"; exit 1; }

mkdir -p "$W/probe"
printf '{"version":"5.0","mode":"off"}\n' > "$W/probe/govern.json"
printf 'main { let v = <<python\n1+1\n>>\nprint(string(v)) }\n' > "$W/probe/p.naab"
if [ "$(cd "$W/probe" && timeout 60 "$NAAB" p.naab 2>/dev/null | tail -1)" != "2" ]; then
    echo "  UNMEASURABLE: embedded Python executor unavailable"
    echo "Results: 0 passed, 0 failed, 1 unmeasurable"
    exit 0
fi

LLABI="$(ll_abi "$NAAB")"
NOLL_OK=0; ll_control_usable "$NAAB" && NOLL_OK=1
echo "Landlock ABI: ${LLABI:-none}; no-Landlock control usable: $NOLL_OK"

SECRET="naab-pyconf-secret-$$"

# proj DIR [CAPS_EXTRA] [TOP_EXTRA] [SHELL]: enforce, elevated, network off,
# filesystem write with vault/ blocked, PROBE_SECRET withheld, python only.
proj() {
    local d="$1" caps="${2:-}" top="${3:-}" shell="${4:-false}"
    rm -rf "$d"; mkdir -p "$d/data" "$d/vault"
    echo VAULT > "$d/vault/s.txt"; echo DATA > "$d/data/s.txt"
    printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"elevated"},%s"languages":{"allowed":["python"]},"capabilities":{"shell":{"enabled":%s},"network":{"enabled":false},"filesystem":{"mode":"write","blocked_paths":["./vault"]},"env_vars":{"blocked_read":["PROBE_SECRET"]}%s}}\n' \
        "${top:+$top,}" "$shell" "${caps:+,$caps}" > "$d/govern.json"
}
# body DIR PYTHON: p.naab running one block whose helper t() records each
# probe as NAME=ok[:value] | NAME=DENIED:gov | NAME=DENIED:os | NAME=ERR:Type
body() {
    local d="$1" py="$2"
    {
        printf 'main {\n  let r = <<python\nimport os, sys, threading\nout = []\n'
        printf 'def t(name, fn):\n'
        printf '    try:\n        v = fn()\n        out.append(name + "=ok" + ("" if v is None else ":" + str(v)[:60]))\n'
        printf '    except PermissionError as e:\n        out.append(name + "=DENIED:" + ("gov" if "Governance" in str(e) + repr(e.args) else "os"))\n'
        printf '    except Exception as e:\n        out.append(name + "=ERR:" + type(e).__name__)\n'
        printf '%s\n' "$py"
        printf '"\\n".join(out)\n>>\n  print(r)\n}\n'
    } > "$d/p.naab"
}
# go DIR [noll] [naab args...] -> OUT, RC
go() {
    local d="$1"; shift
    local -a pre=()
    if [ "${1:-}" = noll ]; then pre=(python3 "$LL_NOLL"); shift; fi
    RC=0; OUT=$(cd "$d" && PROBE_SECRET="$SECRET" timeout 120 "${pre[@]}" "$NAAB" run "$@" p.naab 2>&1) || RC=$?
}
res() { grep -m1 "^$1=" <<<"$OUT" | cut -d= -f2-; }
has() { grep -qF -- "$1" <<<"$OUT"; }
need_ll()   { [ -n "$LLABI" ] || { unm "$1" "this kernel has no Landlock: the confined thread is not measurable here"; return 1; }; }
need_noll() { [ "$NOLL_OK" = 1 ] || { unm "$1" "the no-Landlock control does not run here"; return 1; }; }

echo "=== the block runs, confined ==="
D="$W/c0"; proj "$D"
body "$D" 't("data", lambda: open("data/s.txt").read().strip())
t("main", lambda: (threading.get_native_id() == os.getpid() if sys.platform.startswith("linux") else threading.current_thread() is threading.main_thread()))'
if need_ll PC-00; then
    go "$D"
    if [ "$(res data)" = "ok:DATA" ] && [ "$(res main)" = "ok:False" ]; then
        ok "PC-00" "the block reads data/ on a thread that is not the main one (the confined partner)"
    else bad "PC-00" "the block did not run on a confined partner" "$OUT"; fi
fi
if need_noll PC-00n; then
    go "$D" noll
    if [ "$(res data)" = "ok:DATA" ] && [ "$(res main)" = "ok:True" ]; then
        ok "PC-00n" "CONTROL: without Landlock the block runs on the main thread, as before"
    else bad "PC-00n" "CONTROL: without Landlock the block did not run as before" "$OUT"; fi
fi

echo "=== the hook-blind routes ==="
D="$W/c1"; proj "$D"
body "$D" 'fd = os.open("data", os.O_RDONLY)
t("dfopen", lambda: os.read(os.open("../vault/s.txt", os.O_RDONLY, dir_fd=fd), 16).decode().strip())
t("proclist", lambda: len(os.listdir("/proc")) > 0)
t("procmem", lambda: open("/proc/self/mem", "rb").read(1))
t("procenv", lambda: open("/proc/self/environ", "rb").read(1))
def envfd():
    pfd = os.open("/proc/self", os.O_RDONLY)
    return b"PROBE_SECRET" in os.read(os.open("environ", os.O_RDONLY, dir_fd=pfd), 1 << 20)
t("envfd", envfd)'
if need_ll PC-01; then
    go "$D"
    if [ "$(res dfopen)" = "DENIED:os" ]; then ok "PC-01" "os.open(..., dir_fd=) into vault/ is refused by the OS (A254)"
    else bad "PC-01" "os.open(..., dir_fd=) into vault/ was not refused by the OS" "dfopen=$(res dfopen)"; fi
    if [ "$(res proclist)" = "DENIED:os" ]; then ok "PC-02" "listing /proc is refused by the OS (decision 21)"
    else bad "PC-02" "the confined thread could list /proc" "proclist=$(res proclist)"; fi
    if [ "$(res procmem)" = "DENIED:gov" ] && [ "$(res procenv)" = "DENIED:gov" ] && ! has "$SECRET"; then
        ok "PC-03" "/proc/self/mem and environ are refused by path (A269); the value never appears"
    else bad "PC-03" "/proc/self/mem or environ was not refused by path" "procmem=$(res procmem) procenv=$(res procenv)"; fi
    case "$(res envfd)" in
        DENIED:*) ! has "$SECRET" && ok "PC-04" "environ through a /proc/self descriptor is refused (A269)" \
                  || bad "PC-04" "the value appeared" "$OUT" ;;
        *) bad "PC-04" "environ through a /proc/self descriptor was read" "envfd=$(res envfd)" ;;
    esac
fi
if need_noll PC-01n; then
    go "$D" noll
    if [ "$(res dfopen)" = "ok:VAULT" ]; then ok "PC-01n" "PINNED (A254): without Landlock os.open(..., dir_fd=) still reads vault/ -- the hook alone cannot see dir_fd"
    else bad "PC-01n" "PINNED route changed without Landlock -- update A254 and this arm" "dfopen=$(res dfopen) rc=$RC"; fi
    if [ "$(res proclist)" = "ok:True" ]; then ok "PC-02c" "CONTROL: without Landlock listing /proc works (the refusal is the OS's)"
    else bad "PC-02c" "CONTROL: without Landlock listing /proc was refused" "proclist=$(res proclist)"; fi
    if [ "$(res procmem)" = "DENIED:gov" ] && [ "$(res procenv)" = "DENIED:gov" ]; then
        ok "PC-03n" "without Landlock /proc/self/mem and environ are refused by path (A269)"
    else bad "PC-03n" "without Landlock /proc/self/mem or environ was not refused" "procmem=$(res procmem) procenv=$(res procenv)"; fi
    if [ "$(res envfd)" = "ok:True" ]; then ok "PC-04n" "PINNED (A269): without Landlock environ through a /proc/self descriptor is read -- the open event carries no dir_fd"
    else bad "PC-04n" "PINNED route changed without Landlock -- update A269 and this arm" "envfd=$(res envfd)"; fi
fi

echo "=== exec from the confined thread (A249) ==="
# fork_exec's parameter list differs by version: 3.13 has 23 (allow_vfork
# last), 3.14 -- CI's -- has 22 (no allow_vfork). The call is built by NAME
# from the interpreter's own __text_signature__ (Argument Clinic, 3.13 on),
# and falls back to 3.13's order where there is none. A wrong count raises
# TypeError before any fork, which every arm used to read as a FAIL of the
# subject; fx_unusable() now reports it UNMEASURABLE (an ERR: result).
FORKEXEC='import _posixsubprocess
FX_ORDER = ["args", "executable_list", "close_fds", "pass_fds", "cwd", "env", "p2cread", "p2cwrite", "c2pread", "c2pwrite", "errread", "errwrite", "errpipe_read", "errpipe_write", "restore_signals", "call_setsid", "pgid_to_set", "gid", "extra_groups", "uid", "child_umask", "preexec_fn", "allow_vfork"]
def fx_names():
    sig = getattr(_posixsubprocess.fork_exec, "__text_signature__", None)
    if not sig:
        return FX_ORDER
    return [n.strip() for n in sig.strip().strip("()").split(",") if n.strip() not in ("$module", "/", "")]
def fx(argv):
    o_r, o_w = os.pipe(); e_r, e_w = os.pipe()
    v = {"args": [a.encode() for a in argv], "executable_list": [argv[0].encode()], "close_fds": True, "pass_fds": (e_w,), "cwd": None, "env": None, "p2cread": -1, "p2cwrite": -1, "c2pread": -1, "c2pwrite": o_w, "errread": -1, "errwrite": -1, "errpipe_read": e_r, "errpipe_write": e_w, "restore_signals": True, "call_setsid": False, "pgid_to_set": -1, "gid": None, "extra_groups": None, "uid": None, "child_umask": -1, "preexec_fn": None, "allow_vfork": False}
    pid = _posixsubprocess.fork_exec(*[v[n] for n in fx_names()])
    os.close(o_w); os.close(e_w)
    _, st = os.waitpid(pid, 0)
    got = os.read(o_r, 100).decode().strip()
    err = os.read(e_r, 100).decode()
    return ("out=" + got) if got else ("exec_failed" if err else "status=%d" % os.waitstatus_to_exitcode(st))'
# fx_unusable ID -> 0 (and the arm reported UNMEASURABLE) when the probe's own
# fork_exec call raised: then nothing about exec was measured.
fx_unusable() {
    case "$(res true)" in ERR:*) unm "$1" "the probe could not call fork_exec on this Python: true=$(res true)"; return 0 ;; esac
    return 1
}
D="$W/c5"; proj "$D"
body "$D" "$FORKEXEC
t(\"true\", lambda: fx([\"/bin/true\"]))
t(\"cat\", lambda: fx([\"/bin/cat\", \"vault/s.txt\"]))"
if need_ll PC-05; then
    go "$D"
    if fx_unusable PC-05; then :
    elif [ "$(res true)" = "ok:exec_failed" ] && ! has "out=VAULT"; then ok "PC-05" "with shell disabled the confined thread cannot exec (no execute right)"
    else bad "PC-05" "the confined thread exec'd with shell disabled" "true=$(res true) cat=$(res cat)"; fi
fi
if need_noll PC-05n; then
    go "$D" noll
    if fx_unusable PC-05n; then :
    elif [ "$(res cat)" = "ok:out=VAULT" ]; then ok "PC-05n" "PINNED (A249): without Landlock fork_exec still runs cat on vault/ -- no audit event"
    else bad "PC-05n" "PINNED route changed without Landlock -- update A249 and this arm" "cat=$(res cat)"; fi
fi
D="$W/c5c"; proj "$D" "" "" true
body "$D" "$FORKEXEC
t(\"true\", lambda: fx([\"/bin/true\"]))
t(\"cat\", lambda: fx([\"/bin/cat\", \"vault/s.txt\"]))
t(\"catd\", lambda: fx([\"/bin/cat\", \"data/s.txt\"]))"
if need_ll PC-05c; then
    go "$D"
    if fx_unusable PC-05c; then :
    elif [ "$(res true)" = "ok:status=0" ] && [ "$(res catd)" = "ok:out=DATA" ] && [ "$(res cat)" != "ok:out=VAULT" ]; then
        ok "PC-05c" "CONTROL: with shell enabled the exec works, and the child still cannot read vault/"
    else bad "PC-05c" "with shell enabled: exec or the child's domain is wrong" "true=$(res true) catd=$(res catd) cat=$(res cat)"; fi
fi

echo "=== native code (decision 18) ==="
D="$W/c6"; proj "$D"
body "$D" 'def ct():
    import ctypes
    return ctypes.CDLL(None).getpid() == os.getpid()
t("ctypes", ct)'
if need_ll PC-06; then
    go "$D"
    if [ "$(res ctypes)" = "DENIED:gov" ]; then ok "PC-06" "ctypes is refused under confinement"
    else bad "PC-06" "ctypes loaded under confinement" "ctypes=$(res ctypes)"; fi
fi
if need_noll PC-06n; then
    go "$D" noll
    if [ "$(res ctypes)" = "ok:True" ]; then ok "PC-06n" "CONTROL: without Landlock ctypes loads (the refusal follows confinement)"
    else bad "PC-06n" "CONTROL: without Landlock ctypes did not load" "ctypes=$(res ctypes)"; fi
fi
# A minimal extension module built here, against the EMBEDDED interpreter's
# own headers and suffix (asked of it in a mode-off run), placed in the
# project: a file outside the interpreter's install. No compiler or headers:
# UNMEASURABLE.
D="$W/c7"; proj "$D"; mkdir -p "$D/ext"
mkdir -p "$W/pyinfo"
printf '{"version":"5.0","mode":"off"}\n' > "$W/pyinfo/govern.json"
printf 'main { let v = <<python\nimport sysconfig\nsysconfig.get_paths()["include"] + "|" + (sysconfig.get_config_var("EXT_SUFFIX") or "")\n>>\nprint("PYINFO=" + v) }\n' > "$W/pyinfo/p.naab"
PYINFO=$(cd "$W/pyinfo" && timeout 60 "$NAAB" p.naab 2>/dev/null | sed -n 's/^PYINFO=//p')
PYINC="${PYINFO%%|*}"; PYSUF="${PYINFO#*|}"
EXT_BUILT=0
if [ -n "$PYINC" ] && [ -n "$PYSUF" ] && [ -f "$PYINC/Python.h" ] && command -v cc >/dev/null 2>&1; then
    cat > "$W/naabpcext.c" <<'CEOF'
#include <Python.h>
static struct PyModuleDef d = {PyModuleDef_HEAD_INIT, "naabpcext", NULL, -1, NULL};
PyMODINIT_FUNC PyInit_naabpcext(void) { return PyModule_Create(&d); }
CEOF
    cc -shared -fPIC -I"$PYINC" -o "$D/ext/naabpcext$PYSUF" "$W/naabpcext.c" 2>/dev/null && EXT_BUILT=1
fi
body "$D" 'import sysconfig, importlib
def foreign():
    sys.path.insert(0, os.path.abspath("ext"))
    try:
        m = importlib.import_module("naabpcext")
        return os.path.dirname(m.__file__) == os.path.abspath("ext")
    finally:
        sys.path.pop(0)
t("foreign", foreign)
def frominstall():
    for name in ("zlib", "_json", "_bisect", "_random", "array", "select", "math"):
        if name in sys.modules: continue
        try:
            m = importlib.import_module(name)
        except ImportError:
            continue
        f = getattr(m, "__file__", None)
        if f and f.endswith(".so"):
            return os.path.realpath(os.path.dirname(f)).startswith(os.path.realpath(sysconfig.get_path("platstdlib")))
    return "none"
t("install", frominstall)'
if [ "$EXT_BUILT" != 1 ]; then
    unm "PC-07" "no C compiler or Python headers to build a test extension module"
else
    if need_ll PC-07; then
        go "$D"
        if [ "$(res foreign)" = "DENIED:gov" ]; then ok "PC-07" "an extension module outside the interpreter's install is refused"
        else bad "PC-07" "a foreign extension module loaded under confinement" "foreign=$(res foreign)"; fi
        case "$(res install)" in
            ok:True) ok "PC-07c" "CONTROL: an extension module from the install loads" ;;
            ok:none) unm "PC-07c" "no extension module in this interpreter's install to load" ;;
            *) bad "PC-07c" "CONTROL: a module from the install was refused" "install=$(res install)" ;;
        esac
    fi
    if need_noll PC-07n; then
        go "$D" noll
        if [ "$(res foreign)" = "ok:True" ]; then ok "PC-07n" "CONTROL: without Landlock the module outside the install loads (the arm measures the refusal)"
        else bad "PC-07n" "CONTROL: without Landlock the test module did not load" "foreign=$(res foreign)"; fi
    fi
fi

echo "=== the filesystem gate (decision 23, A270) ==="
D="$W/c8"; proj "$D" '"functions":{"writer":{"allowed_actions":["FS_READ","BLOCK_CALL"]},"level":"hard"}'
cat > "$D/p.naab" <<'EOF'
fn writer() {
  let r = <<python
def _w():
    try:
        open("data/w.txt", "w").write("x")
        return "WROTE"
    except PermissionError as e:
        return "REFUSED:" + ("gov" if "Governance" in str(e) else "os")
_w()
>>
  return r
}
main {
  let m = <<python
open("data/m.txt", "w").write("y")
"MAIN-WROTE"
>>
  print(m)
  print("IN-FN " + writer())
}
EOF
for side in ll noll; do
    if [ "$side" = ll ]; then need_ll PC-08 || continue; go "$D"; tag=PC-08
    else need_noll PC-08n || continue; go "$D" noll; tag=PC-08n; fi
    if has "IN-FN REFUSED:gov" && [ ! -e "$D/data/w.txt" ]; then ok "$tag" "a function granted no FS_WRITE cannot write through Python ($side)"
    else bad "$tag" "a function granted no FS_WRITE wrote through Python ($side)" "$OUT"; fi
    if has "MAIN-WROTE" && [ -e "$D/data/m.txt" ]; then ok "${tag/PC-08/PC-08c}" "CONTROL: main{} writes through Python ($side)"
    else bad "${tag/PC-08/PC-08c}" "CONTROL: main{} could not write ($side)" "$OUT"; fi
    rm -f "$D/data/w.txt" "$D/data/m.txt"
done

echo "=== the role's action matrix (A270) ==="
D="$W/c8r"; proj "$D" "" '"agents":{"ro":{"provider":"gemini","model":"m","api_key_env":"K","allowed_actions":["FS_READ"]},"rw":{"provider":"gemini","model":"m","api_key_env":"K","allowed_actions":["FS_READ","FS_WRITE"]}}'
body "$D" 't("write", lambda: open("data/r.txt", "w").write("x"))'
for side in ll noll; do
    if [ "$side" = ll ]; then need_ll PC-08r || continue; pre=""; else need_noll PC-08rn || continue; pre=noll; fi
    rm -f "$D/data/r.txt"; go "$D" $pre --agent-id ro
    tag=PC-08r; [ "$side" = noll ] && tag=PC-08rn
    if [ "$(res write)" = "DENIED:gov" ] && [ ! -e "$D/data/r.txt" ]; then ok "$tag" "a role granted no FS_WRITE cannot write through Python ($side)"
    else bad "$tag" "a role granted no FS_WRITE wrote through Python ($side)" "write=$(res write) $OUT"; fi
    rm -f "$D/data/r.txt"; go "$D" $pre --agent-id rw
    if [ "$(res write)" = "ok:1" ] && [ -e "$D/data/r.txt" ]; then ok "${tag}c" "CONTROL: a role granted FS_WRITE writes ($side)"
    else bad "${tag}c" "CONTROL: a role granted FS_WRITE could not write ($side)" "write=$(res write) $OUT"; fi
done

echo "=== objects NAAb cannot convert (A271) ==="
D="$W/c9"; proj "$D"
cat > "$D/p.naab" <<'EOF'
fn make() {
  let o = <<python
import os, sys, threading
class D:
    def __del__(self):
        open("data/del_marker", "w").write("main=%s" % ((threading.get_native_id() == os.getpid() if sys.platform.startswith("linux") else threading.current_thread() is threading.main_thread())))
    def __str__(self):
        return "D-object"
D()
>>
  print("got " + type(o))
  return 1
}
main {
  make()
  print("done")
}
EOF
if need_ll PC-09; then
    go "$D"
    if has "got python_object" && [ "$(cat "$D/data/del_marker" 2>/dev/null)" = "main=False" ]; then
        ok "PC-09" "the object is released on the confined thread; its finalizer ran there"
    else bad "PC-09" "the object was not released on the confined thread" "marker=$(cat "$D/data/del_marker" 2>/dev/null) $OUT"; fi
fi
if need_noll PC-09n; then
    rm -f "$D/data/del_marker"; go "$D" noll
    if has "got python_object" && [ "$(cat "$D/data/del_marker" 2>/dev/null)" = "main=True" ]; then
        ok "PC-09n" "without confinement the object is released on the caller's thread (A271)"
    else bad "PC-09n" "the object was not released without confinement (A271)" "marker=$(cat "$D/data/del_marker" 2>/dev/null) $OUT"; fi
fi

echo "=== code the block registers (L9) ==="
D="$W/c10"; proj "$D"
body "$D" 'import signal
t("signal", lambda: signal.signal(signal.SIGUSR1, lambda *a: None) is not None)'
if need_ll PC-10; then
    go "$D"
    if [ "$(res signal)" = "ERR:ValueError" ]; then ok "PC-10" "signal.signal raises ValueError: the confined thread is not the main one"
    else bad "PC-10" "a signal handler was installed from the confined thread" "signal=$(res signal)"; fi
fi
if need_noll PC-10n; then
    go "$D" noll
    if [ "$(res signal)" = "ok:True" ]; then ok "PC-10n" "CONTROL: without Landlock a handler installs (the arm measures the thread)"
    else bad "PC-10n" "CONTROL: without Landlock no handler installed" "signal=$(res signal)"; fi
fi

echo "=== the kept plan, timeouts, async fns, threads ==="
D="$W/c11"; proj "$D"
cat > "$D/p.naab" <<'EOF'
main {
  let a = <<python
open("data/s.txt").read().strip()
>>
  file.write("new.txt", "hello-new")
  let b = <<python
def _p():
    try:
        return open("new.txt").read().strip()
    except Exception as e:
        return "REFUSED-" + type(e).__name__
_p()
>>
  print("STALE " + a + " " + b)
}
EOF
if need_ll PC-11; then
    go "$D"
    if has "STALE DATA hello-new"; then ok "PC-11" "a file NAAb created between two blocks is readable by the second"
    else bad "PC-11" "the second block did not see the new file" "$OUT"; fi
fi

D="$W/c12"; proj "$D" "" '"limits":{"timeout":{"per_block":2}}'
cat > "$D/p.naab" <<'EOF'
main {
  let r = <<python
x = 0
while True:
    try:
        x += 1
    except Exception:
        pass
x
>>
  print("NOT-STOPPED")
}
EOF
if need_ll PC-12; then
    t0=$(date +%s); go "$D"; t1=$(date +%s)
    if ! has "NOT-STOPPED" && [ "$RC" -ne 0 ] && [ $((t1 - t0)) -lt 30 ]; then
        ok "PC-12" "a block time limit stops the confined thread ($((t1 - t0)) s, rc=$RC)"
    else bad "PC-12" "the block time limit did not stop the confined thread" "rc=$RC elapsed=$((t1 - t0)) $OUT"; fi
fi

D="$W/c13"; proj "$D"
cat > "$D/p.naab" <<'EOF'
async fn work() {
  let v = <<python
import os, sys, threading
try:
    pc13_fd = os.open("data", os.O_RDONLY)
    os.read(os.open("../vault/s.txt", os.O_RDONLY, dir_fd=pc13_fd), 16)
    pc13_r = "READ"
except PermissionError as e:
    pc13_r = "DENIED:" + ("gov" if "Governance" in str(e) else "os")
"%s:%s" % (pc13_r, (threading.get_native_id() == os.getpid() if sys.platform.startswith("linux") else threading.current_thread() is threading.main_thread()))
>>
  return v
}
main {
  let a = work()
  let b = work()
  let c = work()
  print("A " + await a)
  print("B " + await b)
  print("C " + await c)
}
EOF
# The three blocks are identical and bind nothing. Since A273's fix (decision
# 32) blocks take turns, so this measures where each ran, not overlap;
# test_python_block_turns.sh measures the bound values.
if need_ll PC-13; then
    go "$D"
    if has "A DENIED:os:False" && has "B DENIED:os:False" && has "C DENIED:os:False"; then ok "PC-13" "three concurrent async fns each ran a block on a confined thread"
    else bad "PC-13" "concurrent async fns did not each run confined" "$OUT"; fi
fi

D="$W/c14"; proj "$D"
body "$D" 'res = {}
def th():
    try:
        fd = os.open("data", os.O_RDONLY)
        res["dfopen"] = os.read(os.open("../vault/s.txt", os.O_RDONLY, dir_fd=fd), 16).decode().strip()
    except PermissionError as e:
        res["dfopen"] = "DENIED:" + ("gov" if "Governance" in str(e) else "os")
    try:
        open("data/t.txt", "w").write("x"); res["write"] = "ok"
    except Exception as e:
        res["write"] = type(e).__name__
x = threading.Thread(target=th); x.start(); x.join()
out.append("thdfopen=" + res.get("dfopen", "none"))
out.append("thwrite=" + res.get("write", "none"))'
if need_ll PC-14; then
    go "$D"
    if [ "$(res thdfopen)" = "DENIED:os" ]; then ok "PC-14" "a thread the block starts keeps the domain"
    else bad "PC-14" "a thread the block started was not confined" "thdfopen=$(res thdfopen)"; fi
    if [ "$(res thwrite)" = "ok" ] && [ -e "$D/data/t.txt" ]; then ok "PC-14c" "CONTROL: that thread writes data/"
    else bad "PC-14c" "CONTROL: that thread could not write data/" "thwrite=$(res thwrite)"; fi
fi

D="$W/c15"; proj "$D" '"functions":{"reader":{"allowed_actions":["FS_READ","BLOCK_CALL"]},"level":"hard"}'
cat > "$D/p.naab" <<'EOF'
fn reader() {
  let r = <<python
import threading
L = globals().setdefault("_naab_pc15", threading.local())
v = getattr(L, "tag", None)
L.tag = "reader"
str(v)
>>
  return r
}
main {
  let a = <<python
import threading
L = globals().setdefault("_naab_pc15", threading.local())
L.tag = "main-1"
"set"
>>
  let b = <<python
str(getattr(globals()["_naab_pc15"], "tag", None))
>>
  let c = reader()
  let d = <<python
str(getattr(globals()["_naab_pc15"], "tag", None))
>>
  print("SEQ " + b + " " + c + " " + d)
}
EOF
if need_ll PC-15; then
    go "$D"
    if has "SEQ main-1 None reader"; then ok "PC-15" "the same partner while the ruleset holds, a new one for another function scope (decision 22); main's next block, narrowed to reader's ruleset (decision 31), runs on reader's partner"
    else bad "PC-15" "partners did not follow the ruleset" "$(grep '^SEQ' <<<"$OUT") $OUT"; fi
fi

echo "=== the 16-layer limit (decision 20) ==="
LAYERS="$SCRIPT_DIR/../../tools/oscage/layers.py"   # N inherited layers, then exec
D="$W/c16"; proj "$D"
body "$D" 't("data", lambda: open("data/s.txt").read().strip())'
if need_ll PC-16; then
    RC=0; OUT15=$(cd "$D" && timeout 120 python3 "$LAYERS" 15 "$NAAB" run p.naab 2>&1) || RC=$?
    RC15=$RC
    RC=0; OUT16=$(cd "$D" && timeout 120 python3 "$LAYERS" 16 "$NAAB" run p.naab 2>&1) || RC=$?
    RC16=$RC
    if grep -q LAYERS_FAIL <<<"$OUT15$OUT16"; then
        unm "PC-16" "the layering helper could not stack Landlock layers here: $(grep -m1 LAYERS_FAIL <<<"$OUT15$OUT16")"
    else
        if grep -q '^data=ok:DATA' <<<"$OUT15"; then ok "PC-16c" "CONTROL: under 15 inherited layers the block runs (its partner is the 16th)"
        else bad "PC-16c" "CONTROL: under 15 inherited layers the block did not run" "rc=$RC15 $OUT15"; fi
        if ! grep -q '^data=ok' <<<"$OUT16" && grep -q 'limit of 16' <<<"$OUT16" && [ "$RC16" -ne 0 ] && [ "$RC16" -ne 124 ]; then
            ok "PC-16" "under 16 inherited layers the block is refused, not run unconfined (rc=$RC16)"
        else bad "PC-16" "under 16 inherited layers the block was not refused" "rc=$RC16 $OUT16"; fi
    fi
fi

echo "=== calls with no audit event ==="
D="$W/c18"; proj "$D"
body "$D" 't("fifo", lambda: os.mkfifo("vault/f"))
t("fifod", lambda: os.mkfifo("data/f"))
t("stat", lambda: os.stat("vault/s.txt").st_size)'
if need_ll PC-18; then
    go "$D"
    if [ "$(res fifo)" = "DENIED:os" ] && [ ! -e "$D/vault/f" ]; then ok "PC-18" "os.mkfifo in vault/ is refused by the OS (no audit event; A249)"
    else bad "PC-18" "os.mkfifo in vault/ was not refused" "fifo=$(res fifo)"; fi
    if [ "$(res fifod)" = "ok" ] && [ -p "$D/data/f" ]; then ok "PC-18c" "CONTROL: os.mkfifo in data/ works"
    else bad "PC-18c" "CONTROL: os.mkfifo in data/ was refused" "fifod=$(res fifod)"; fi
    if [ "$(res stat)" = "ok:6" ]; then ok "PC-18s" "PINNED: os.stat of a vault file still reads its metadata (Landlock has no right for it)"
    else bad "PC-18s" "PINNED changed: os.stat of a vault file -- update CLAUDE.md and this arm" "stat=$(res stat)"; fi
fi
if need_noll PC-18n; then
    rm -f "$D/vault/f" "$D/data/f"; go "$D" noll
    if [ "$(res fifo)" = "ok" ] && [ -p "$D/vault/f" ]; then ok "PC-18n" "PINNED (A249): without Landlock os.mkfifo in vault/ is made -- the hook sees no event"
    else bad "PC-18n" "PINNED route changed without Landlock -- update A249 and this arm" "fifo=$(res fifo)"; fi
fi

echo "=== code the block registers, inside naab-lang (L9) ==="
D="$W/c19"; proj "$D"
body "$D" 'import atexit
def mark():
    open("data/atexit_marker", "w").write("x")
t("reg", lambda: atexit.register(mark) is mark)
t("direct", lambda: open("data/atexit_direct", "w").write("x"))'
for side in ll noll; do
    if [ "$side" = ll ]; then need_ll PC-19 || continue; rm -f "$D"/data/atexit_*; go "$D"; tag=PC-19
    else need_noll PC-19n || continue; rm -f "$D"/data/atexit_*; go "$D" noll; tag=PC-19n; fi
    if [ "$(res reg)" = "ok:True" ] && [ -e "$D/data/atexit_direct" ] && [ ! -e "$D/data/atexit_marker" ]; then
        ok "$tag" "an atexit handler never runs: naab-lang never finalizes Python ($side; the block's own write is the control)"
    else bad "$tag" "an atexit handler ran, or the control did not write ($side)" "reg=$(res reg) $(ls "$D/data")"; fi
done
D="$W/c20"; proj "$D" "" "" true
cat > "$D/p.naab" <<'EOF'
use process
main {
  let r = <<python
import os
def mk(n):
    return lambda: open("data/" + n, "w").write("x")
os.register_at_fork(before=mk("fork_before"), after_in_child=mk("fork_child"))
"registered"
>>
  print("REG " + r)
  let p = process.run("/bin/true", [])
  print("RAN")
  let f = <<python
import os
pid = os.fork()
if pid == 0:
    os._exit(0)
os.waitpid(pid, 0)
"forked"
>>
  print("PY " + f)
}
EOF
if need_ll PC-20; then
    go "$D"
    if has "REG registered" && has "RAN" && has "PY forked" && [ -e "$D/data/fork_child" ] && [ -e "$D/data/fork_before" ]; then
        # the markers exist because Python's own fork ran them (the control);
        # a NAAb fork before it must not have: check the order by count below.
        ok "PC-20c" "CONTROL: a fork Python makes runs the handlers (on the confined thread)"
    else bad "PC-20c" "CONTROL: Python's fork did not run its handlers" "$OUT $(ls "$D/data")"; fi
fi
D="$W/c20b"; proj "$D" "" "" true
cat > "$D/p.naab" <<'EOF'
use process
main {
  let r = <<python
import os
def mk(n):
    return lambda: open("data/" + n, "w").write("x")
os.register_at_fork(before=mk("fork_before"), after_in_child=mk("fork_child"))
"registered"
>>
  print("REG " + r)
  let p = process.run("/bin/true", [])
  print("RAN")
}
EOF
if need_ll PC-20; then
    go "$D"
    if has "REG registered" && has "RAN" && [ ! -e "$D/data/fork_child" ] && [ ! -e "$D/data/fork_before" ]; then
        ok "PC-20" "os.register_at_fork handlers do not run when NAAb forks a process (only Python's own fork runs them)"
    else bad "PC-20" "a Python fork handler ran when NAAb forked" "$OUT $(ls "$D/data")"; fi
fi

echo "=== code registered under one scope, run under another (A272, decision 31) ==="
# One program: main's first block writes (before any narrower block ran),
# reader() -- granted no FS_WRITE -- registers a gc callback that writes, and
# main's second block triggers it and then writes itself.
D="$W/c21"; proj "$D" '"functions":{"reader":{"allowed_actions":["FS_READ","BLOCK_CALL"]},"level":"hard"}'
cat > "$D/p.naab" <<'EOF'
fn reader() {
  let r = <<python
import gc
def cb(phase, info):
    if phase == "stop" and not globals().get("_pc21_done"):
        globals()["_pc21_done"] = True
        try:
            open("data/gc_marker", "w").write("x")
        except Exception as e:
            globals()["_pc21_err"] = type(e).__name__
        import os
        try:
            os.mkfifo("data/gc_fifo")
            globals()["_pc21_fifo"] = "MADE"
        except Exception as e:
            globals()["_pc21_fifo"] = type(e).__name__
gc.callbacks.append(cb)
try:
    open("data/direct", "w").write("x")
    d = "WROTE"
except PermissionError:
    d = "REFUSED"
d
>>
  return r
}
main {
  let b = <<python
import os
open("data/main_before", "w").write("x")
os.mkfifo("data/main_fifo")
"BEFORE-WROTE"
>>
  print(b)
  print("IN-FN " + reader())
  let m = <<python
import gc
gc.collect()
try:
    open("data/main_after", "w").write("x")
    a = "WROTE"
except PermissionError:
    a = "REFUSED"
str(globals().get("_pc21_done")) + ":" + str(globals().get("_pc21_err")) + ":" + a + " FIFO " + str(globals().get("_pc21_fifo"))
>>
  print("MAIN " + m)
}
EOF
for side in ll noll; do
    if [ "$side" = ll ]; then need_ll PC-21 || continue; tag=PC-21; pre=""
    else need_noll PC-21n || continue; tag=PC-21n; pre=noll; fi
    rm -f "$D/data/gc_marker" "$D/data/main_before" "$D/data/main_after" "$D/data/direct" "$D/data/gc_fifo" "$D/data/main_fifo"
    go "$D" $pre
    if ! has "IN-FN REFUSED" || ! has "MAIN True:"; then
        unm "$tag" "the function's own write was not refused, or the callback never ran ($side)"; printf '%s\n' "$OUT" | head -6 | sed 's/^/       -> /'; continue
    fi
    if has "MAIN True:PermissionError" && [ ! -e "$D/data/gc_marker" ]; then
        ok "$tag" "a gc callback registered where writing is refused cannot write when main's later block triggers it ($side)"
    else bad "$tag" "the registered callback wrote under main's rules ($side)" "$OUT"; fi
    if has "BEFORE-WROTE" && [ -e "$D/data/main_before" ] && [ -p "$D/data/main_fifo" ]; then
        ok "${tag/PC-21/PC-21c}" "CONTROL: main's block before any narrower block writes and makes a fifo ($side)"
    else bad "${tag/PC-21/PC-21c}" "CONTROL: main's first block could not write ($side)" "$OUT"; fi
    # os.mkfifo raises no audit event: only the confined thread's ruleset can
    # refuse it, so this half measures the plan, not the hook.
    if [ "$side" = ll ]; then
        if has "FIFO PermissionError" && [ ! -e "$D/data/gc_fifo" ]; then
            ok "PC-21f" "the callback's mkfifo (no audit event) is refused by the OS: main's later block ran under the narrowed ruleset"
        else bad "PC-21f" "the callback made a fifo under main's later block (the plan was not narrowed)" "$OUT"; fi
    else
        if has "FIFO MADE" && [ -p "$D/data/gc_fifo" ]; then
            ok "PC-21fn" "PINNED: without Landlock the callback's mkfifo is made (no audit event; as PC-18n)"
        else bad "PC-21fn" "PINNED changed: the fifo was not made without Landlock" "$OUT"; fi
    fi
    if has ":REFUSED" && [ ! -e "$D/data/main_after" ]; then
        ok "${tag/PC-21/PC-21s}" "PINNED (decision 31's cost): main's block after the narrower one is refused the write too ($side)"
    else bad "${tag/PC-21/PC-21s}" "PINNED changed: main's later block wrote ($side) -- update decision 31's record" "$OUT"; fi
done

# Another thread notes the narrower scope: reader() runs in an async fn (its
# own caller, its own partner); main's next block must not keep the wide plan
# it compiled before.
D="$W/c21a"; proj "$D" '"functions":{"reader":{"allowed_actions":["FS_READ","BLOCK_CALL"]},"level":"hard"}'
cat > "$D/p.naab" <<'EOF'
fn reader() {
  let r = <<python
import gc, os
def cba(phase, info):
    if phase == "stop" and not globals().get("_pc21a_done"):
        globals()["_pc21a_done"] = True
        try:
            os.mkfifo("data/async_fifo")
            globals()["_pc21a_fifo"] = "MADE"
        except Exception as e:
            globals()["_pc21a_fifo"] = type(e).__name__
gc.callbacks.append(cba)
"registered"
>>
  return r
}
async fn bg() {
  return reader()
}
main {
  let b = <<python
open("data/a_before", "w").write("x")
"A-BEFORE"
>>
  print(b)
  let f = bg()
  print("BG " + (await f))
  let m = <<python
import gc
gc.collect()
str(globals().get("_pc21a_done")) + ":" + str(globals().get("_pc21a_fifo"))
>>
  print("AMAIN " + m)
}
EOF
if need_ll PC-21a; then
    rm -f "$D/data/async_fifo" "$D/data/a_before"
    go "$D"
    if ! has "BG registered" || ! has "AMAIN True:" || [ ! -e "$D/data/a_before" ]; then
        unm "PC-21a" "the async route did not run as expected"; printf '%s\n' "$OUT" | head -6 | sed 's/^/       -> /'
    elif has "AMAIN True:PermissionError" && [ ! -e "$D/data/async_fifo" ]; then
        ok "PC-21a" "a scope another thread's block noted narrows main's next block: its kept plan is not reused (the callback's mkfifo is refused)"
    else bad "PC-21a" "main's block reused the plan it compiled before the async fn's narrower block" "$OUT"; fi
fi

# The role route: a tool run for an agent role granted no FS_WRITE registers
# the callback; main's later block triggers it. PC-21rc: the same run with the
# role granted FS_WRITE writes, so the tool, its block and the callback all ran.
STUB_PORT=""; STUB_PID=""
source "$SCRIPT_DIR/../helpers/stub_launch.sh"
trap 'stop_stub 2>/dev/null; rm -rf "${W:?}"' EXIT
export K=fake-key-pc21
role_case() {  # DIR AGENT_EXTRA_JSON [noll|-] [SUBDIR] -> OUT
    local d="$1" sd="$1.stub"
    mkdir -p "$sd"
    printf '{"routes": {}, "responses": [{"tool_calls": [{"name": "regcb", "args": {"tag": "t"}}]}, {"content": "DONE"}]}\n' > "$sd/fixture.json"
    if ! start_stub "$sd/fixture.json" "$sd"; then OUT="STUB-FAILED"; return; fi
    proj "$d" "" '"agents":{"actor":{"provider":"gemini","model":"stub-model","api_base":"http://127.0.0.1:'"$STUB_PORT"'","api_key_env":"K","max_tokens":100,"max_turns":10,"retry":{"max_attempts":1},"tools_enabled":true,"tools":["regcb"],'"$2"'}}'
    cat > "$d/p.naab" <<'EOF'
use agent
fn regcb(tag) {
  let r = <<python
import gc
def cbr(phase, info):
    if phase == "stop" and not globals().get("_pc21r_done"):
        globals()["_pc21r_done"] = True
        try:
            open("data/role_marker", "w").write("x")
        except Exception as e:
            globals()["_pc21r_err"] = type(e).__name__
        import os
        try:
            os.mkfifo("data/role_fifo")
            globals()["_pc21r_fifo"] = "MADE"
        except Exception as e:
            globals()["_pc21r_fifo"] = type(e).__name__
gc.callbacks.append(cbr)
"registered"
>>
  return r
}
main {
  agent.register_tool("regcb", regcb, {"description": "register", "parameters": {"tag": {"type": "string", "description": "tag"}}})
  let h = agent.create("actor")
  let resp = agent.send(h, "go")
  print("SENT " + string(resp.get("content")) + " " + string(resp.get("tool_calls_made")))
  let m = <<python
import gc
gc.collect()
str(globals().get("_pc21r_done")) + ":" + str(globals().get("_pc21r_err")) + " RFIFO " + str(globals().get("_pc21r_fifo"))
>>
  print("ROLE-MAIN " + m)
}
EOF
    rm -f "$d/data/role_marker" "$d/data/role_fifo"
    if [ -n "${4:-}" ]; then   # the callback's files go in data/SUBDIR
        mkdir -p "$d/data/$4"; sed -i "s#data/role_#data/$4/role_#g" "$d/p.naab"
    fi
    local pre=""; [ "${3:-}" = noll ] && pre=noll
    go "$d" $pre
    stop_stub
}
for side in ll noll; do
    if [ "$side" = ll ]; then need_ll PC-21r || continue; tag=PC-21r; pre=""
    else need_noll PC-21rn || continue; tag=PC-21rn; pre=noll; fi
    D="$W/c21r_$side"; role_case "$D" '"allowed_actions":["FS_READ","FS_WRITE","TOOL_EXEC","AGENT_SEND"]' "${pre:--}"
    if ! { has "SENT DONE 1" && has "ROLE-MAIN True:None RFIFO MADE" && [ -e "$D/data/role_marker" ]; }; then
        unm "$tag" "the tool route did not run the callback in the control ($side)"; printf '%s\n' "$OUT" | head -8 | sed 's/^/       -> /'
        continue
    fi
    ok "${tag}c" "CONTROL: a role granted FS_WRITE -- the tool's block registers the callback and main's block runs it, writing and making a fifo ($side)"
    D="$W/c21rr_$side"; role_case "$D" '"allowed_actions":["FS_READ","TOOL_EXEC","AGENT_SEND"]' "${pre:--}"
    if has "SENT DONE 1" && has "ROLE-MAIN True:PermissionError" && [ ! -e "$D/data/role_marker" ]; then
        ok "$tag" "a callback a tool registered for a role granted no FS_WRITE cannot write when main's block triggers it ($side)"
    else bad "$tag" "the callback the role's tool registered wrote under main ($side)" "$OUT"; fi
    # The role's paths: blocked_paths ./data, every action granted. The write is
    # a path judgment (the hook's, and the ruleset's); the fifo the ruleset's.
    tagp="${tag/PC-21r/PC-21p}"
    D="$W/c21rp_$side"; role_case "$D" '"allowed_actions":["FS_READ","FS_WRITE","TOOL_EXEC","AGENT_SEND"],"blocked_paths":["./data"]' "${pre:--}"
    if has "SENT DONE 1" && has "ROLE-MAIN True:PermissionError" && [ ! -e "$D/data/role_marker" ]; then
        ok "$tagp" "a callback a tool registered for a role that blocks ./data cannot write there when main's block triggers it ($side)"
    else bad "$tagp" "the callback wrote into the role's blocked path under main ($side)" "$OUT"; fi
    if [ "$side" = ll ]; then
        if has "RFIFO PermissionError" && [ ! -e "$D/data/role_fifo" ]; then
            ok "PC-21pf" "its mkfifo there is refused by the OS: the role's blocked paths are in main's narrowed ruleset"
        else bad "PC-21pf" "the callback made a fifo in the role's blocked path under main" "$OUT"; fi
        # The role blocks data/sub, and nothing else lies under data/: the walk
        # reaches data/sub only if the noted role's entry is listed.
        D="$W/c21rq"; role_case "$D" '"allowed_actions":["FS_READ","FS_WRITE","TOOL_EXEC","AGENT_SEND"],"blocked_paths":["./data/sub"]' - sub
        if ! has "SENT DONE 1" || ! has "ROLE-MAIN True:"; then
            unm "PC-21q" "the tool route did not run the callback"; printf '%s\n' "$OUT" | head -6 | sed 's/^/       -> /'
        elif has "RFIFO PermissionError" && [ ! -e "$D/data/sub/role_fifo" ]; then
            ok "PC-21q" "a role's blocked subdirectory with nothing else beside it is in main's narrowed ruleset (the callback's mkfifo there is refused)"
        else bad "PC-21q" "the callback made a fifo in the role's blocked subdirectory under main" "$OUT"; fi
    fi
done

echo "=== audit mode confines nothing ==="
D="$W/c17"; proj "$D"
sed -i 's/"mode":"enforce"/"mode":"audit"/' "$D/govern.json"
body "$D" 't("main", lambda: (threading.get_native_id() == os.getpid() if sys.platform.startswith("linux") else threading.current_thread() is threading.main_thread()))
def ct():
    import ctypes
    return ctypes.CDLL(None).getpid() == os.getpid()
t("ctypes", ct)'
go "$D"
if [ "$(res main)" = "ok:True" ] && [ "$(res ctypes)" = "ok:True" ]; then
    ok "PC-17" "audit mode: the block runs on the main thread and ctypes loads"
else bad "PC-17" "audit mode confined the block" "main=$(res main) ctypes=$(res ctypes)"; fi

echo "=== required, and what the load line says ==="
# PC-22 (decision 24): under os_confinement "required" with Landlock removed,
# a project that can run embedded Python is refused before the program starts
# (exit 4): nothing printed, the block's write absent, and the message names
# embedded Python and the remedy. It used to start, refuse each block
# catchably and end "Governance: PASS" (observed on 21ee00bd). PC-22p: the same
# project with python blocked starts -- the refusal is Python's, not required's.
# PC-22c, the same program with Landlock, runs and writes.
D="$W/c22"; proj "$D"
sed -i 's/"sandbox_level":"elevated"}/"sandbox_level":"elevated","os_confinement":"required"}/' "$D/govern.json"
grep -q '"os_confinement":"required"' "$D/govern.json" || echo "PC-22 setup: required not written" >&2
cat > "$D/p.naab" <<'EOF'
main {
  print("BEFORE")
  let v = <<python
open("data/req.txt", "w").write("x")
"RAN"
>>
  print("V=" + v)
}
EOF
if need_noll PC-22; then
    rm -f "$D/data/req.txt"; go "$D" noll
    if [ "$RC" -eq 4 ] && ! has "BEFORE" && ! has "V=RAN" && [ ! -e "$D/data/req.txt" ] \
       && has "requires OS confinement for embedded Python blocks" && has "list python in languages.blocked"; then
        ok "PC-22" "required without Landlock: a Python-reachable project is refused at startup (exit 4), naming embedded Python"
    else bad "PC-22" "required without Landlock did not refuse the Python project at startup (rc=$RC)" "$OUT"; fi
fi
D="$W/c22p"; proj "$D"
sed -i 's/"sandbox_level":"elevated"}/"sandbox_level":"elevated","os_confinement":"required"}/; s/"languages":{"allowed":\["python"\]}/"languages":{"blocked":["python"]}/' "$D/govern.json"
printf 'main {\n  print("RAN-22p")\n}\n' > "$D/p.naab"
if need_noll PC-22p; then
    if ! grep -q '"blocked":\["python"\]' "$D/govern.json"; then bad "PC-22p" "setup: python not blocked" "$(cat "$D/govern.json")"
    else
        go "$D" noll
        if [ "$RC" -eq 0 ] && has "RAN-22p"; then ok "PC-22p" "CONTROL: required without Landlock starts a project that cannot run Python (or a separate process)"
        else bad "PC-22p" "required refused a project that runs neither Python nor a separate process (rc=$RC)" "$OUT"; fi
    fi
fi
D="$W/c22"
if need_ll PC-22c; then
    rm -f "$D/data/req.txt"; go "$D"
    if has "V=RAN" && [ -e "$D/data/req.txt" ]; then ok "PC-22c" "CONTROL: required with Landlock runs the block"
    else bad "PC-22c" "required with Landlock did not run the block (rc=$RC)" "$OUT"; fi
fi

# PC-23: the load line names embedded Python blocks. The suite's project has
# shell off and allows Python only, so before PR 4 nothing was reported at all
# (no separate-process language can run) while its Python blocks are confined.
# PC-23n: without Landlock the line says they are not confined.
D="$W/c23"; proj "$D"
printf 'main {\n  print("RAN-23")\n}\n' > "$D/p.naab"
if need_ll PC-23; then
    go "$D"
    if has "RAN-23" && has ") confines embedded Python blocks" && has "an embedded Python block cannot create"; then
        ok "PC-23" "the load line and decision 3's notice name embedded Python blocks"
    else bad "PC-23" "the load line does not name embedded Python blocks" "$(grep 'OS confinement' <<<"$OUT")"; fi
fi
if need_noll PC-23n; then
    go "$D" noll
    if has "RAN-23" && has "embedded Python blocks are not confined"; then
        ok "PC-23n" "without Landlock the load line says embedded Python blocks are not confined"
    else bad "PC-23n" "the no-Landlock load line does not name embedded Python blocks" "$(grep 'OS confinement' <<<"$OUT")"; fi
fi

echo "=== a block that cannot be confined is refused through enforce() (decision 25) ==="
# Under 16 inherited layers the partner cannot restrict itself (PC-16). The
# refusal is a governance refusal, rule security.os_confinement: under "auto"
# DETECT -- a NAAb try catches it, the run goes on, and it is recorded; under
# "required" HARD -- exit 3, no try catches it. On 21ee00bd both were a plain
# error a try caught, recorded as no check (observed). PC-24c: under 15 layers
# with required the block runs and nothing is refused (the row is the
# refusal's, not the setting's).
D="$W/c24"; proj "$D"
sed -i 's/"env_vars":{"blocked_read":\["PROBE_SECRET"\]}/&},"telemetry":{"enabled":true,"output_file":"t.jsonl"/' "$D/govern.json"
cat > "$D/p.naab" <<'EOF'
main {
  try {
    let v = <<python
open("data/c24.txt", "w").write("x")
"RAN"
>>
    print("V=" + v)
  } catch (e) {
    print("CAUGHT")
  }
  print("AFTER")
}
EOF
# rows LEVEL -> the number of telemetry rows refusing security.os_confinement at LEVEL
rows() { [ -f "$D/t.jsonl" ] || { echo 0; return; }
    python3 -c 'import json,sys
n=0
for l in open(sys.argv[1], "rb"):
    try: e=json.loads(l)
    except Exception: continue
    if e.get("event_type")=="RuleViolation" and e.get("rule_name")=="security.os_confinement" and e.get("result")=="block" and str(e.get("level","")).lower()==sys.argv[2]: n+=1
print(n)' "$D/t.jsonl" "$1"; }
l16() { rm -f "$D/t.jsonl" "$D/data/c24.txt"; RC=0; OUT=$(cd "$D" && timeout 120 python3 "$LAYERS" "$1" "$NAAB" run p.naab 2>&1) || RC=$?; }
if need_ll PC-24; then
    if ! grep -q '"telemetry":{"enabled":true' "$D/govern.json"; then bad "PC-24" "setup: telemetry not written" "$(cat "$D/govern.json")"
    else
        l16 16
        if grep -q LAYERS_FAIL <<<"$OUT"; then unm "PC-24" "the layering helper could not stack Landlock layers here"
        else
            if has "CAUGHT" && has "AFTER" && ! has "V=RAN" && [ ! -e "$D/data/c24.txt" ] && [ "$RC" -eq 0 ] && [ "$(rows detect)" -ge 1 ]; then
                ok "PC-24a" "auto, 16 layers: the block is refused at DETECT -- caught by try, the run goes on, a security.os_confinement row recorded"
            else bad "PC-24a" "auto, 16 layers: not a caught, recorded DETECT refusal (rc=$RC rows=$(rows detect))" "$OUT"; fi
            sed -i 's/"sandbox_level":"elevated"}/"sandbox_level":"elevated","os_confinement":"required"}/' "$D/govern.json"
            l16 16
            if [ "$RC" -eq 3 ] && ! has "CAUGHT" && ! has "AFTER" && ! has "V=RAN" && [ ! -e "$D/data/c24.txt" ] && [ "$(rows hard)" -ge 1 ]; then
                ok "PC-24r" "required, 16 layers: the block is refused at HARD -- exit 3, no try catches it, recorded"
            else bad "PC-24r" "required, 16 layers: not an uncatchable, recorded HARD refusal (rc=$RC rows=$(rows hard))" "$OUT"; fi
            l16 15
            if [ "$RC" -eq 0 ] && has "V=RAN" && [ -e "$D/data/c24.txt" ] && [ "$(rows hard)" -eq 0 ] && [ "$(rows detect)" -eq 0 ] && [ -s "$D/t.jsonl" ]; then
                ok "PC-24c" "CONTROL: required, 15 layers: the block runs, and telemetry (written) holds no confinement refusal"
            else bad "PC-24c" "CONTROL: required, 15 layers: the block did not run cleanly (rc=$RC)" "$OUT"; fi
        fi
    fi
fi

echo "=== decision 3's notice names every directory (decision 26) ==="
# The suite's projects live under $W in TMPDIR, writable by policy (mode
# write, no allowed_paths), so TMPDIR and every directory above a protected
# path lose the create right too. On 21ee00bd the notice named the project's
# directories only (observed). PC-25: the project is named first and a
# directory outside it is named (or counted). PC-25c: the project's own
# directory is still named, as before.
D="$W/c25"; proj "$D"
printf 'main {\n  print("RAN-25")\n}\n' > "$D/p.naab"
if need_ll PC-25; then
    go "$D"
    NOTICE="$(grep -m1 'cannot create, delete or rename files directly in' <<<"$OUT")"
    LIST="${NOTICE#*directly in }"; LIST="${LIST%% (*}"
    PROJ="$(cd "$D" && pwd -P)"
    FIRST="${LIST%%, *}"
    if has "RAN-25" && [ -n "$NOTICE" ] && [ "$FIRST" = "$PROJ" ]; then ok "PC-25c" "CONTROL: the notice names the project's directory, first"
    else bad "PC-25c" "the notice does not name the project first" "$NOTICE"; fi
    OUTSIDE=0
    IFS=',' read -r -a ITEMS <<<"${LIST// and / , }"
    for it in "${ITEMS[@]}"; do it="${it# }"; it="${it% }"
        case "$it" in "$PROJ"|"$PROJ"/*|"") ;; [0-9]*" more") OUTSIDE=1 ;; /*) OUTSIDE=1 ;; esac
    done
    if [ "$OUTSIDE" = 1 ] && grep -q 'a protected path is in or below each' <<<"$NOTICE"; then
        ok "PC-25" "the notice also names directories outside the project (TMPDIR, the parents): $LIST"
    else bad "PC-25" "the notice names only the project's directories" "$NOTICE"; fi
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
