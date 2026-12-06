#!/usr/bin/env bash
# ============================================================
# test_python_hook_metadata.sh -- embedded Python's audit hook judges every
# path call it sees, at the path the OS will use (Bundle 24 PR 2)
#
# THE FAILURES THIS CATCHES (each observed on master 8b6904ee, sandbox
# standard and elevated, blocked_paths ["./vault"], Governance: PASS):
#
#   A249  chmod, chown, utime, mkdir, the xattr calls and the directory
#         listings took effect on a blocked path: the hook judged only open()
#         and the rename/remove family (#311 left os.mkdir out for __pycache__
#         and makedirs; HI arms show a refused mkdir there is what the caller
#         already expects).
#   A254  a dir_fd= call was judged against the working directory while the OS
#         resolves it against the descriptor: os.remove("../vault/s.txt",
#         dir_fd=<fd of data>) deleted the blocked file.
#   A255  os.link judged only the new name: a hard link from data/ to a blocked
#         file read it and overwrote it.
#   A256  the hook read a path only when it was a str: open(b"vault/s.txt")
#         read the blocked file.
#   carve-out  a read under one of the interpreter's module-search roots
#         skipped every check, so an operator's PYTHONPATH naming the project
#         exempted its blocked files, and the raw prefix match covered a
#         sibling directory (/x/proj covered /x/projx/vault).
#
# Arms (every refusal arm beside a success arm through the same run):
#   HM-00  CONTROL the calls take effect when nothing is blocked (probe live)
#   HM-01..HM-08  chmod chown utime mkdir listdir scandir and the xattr calls
#          refused on vault/, with no effect; each HM-xxc the same call on data/
#   HF-00  the events carry dir_fd in the slots the hook's table reads
#   HF-01..HF-06  dir_fd forms of remove, rename, mkdir, chmod, utime, link
#          refused when the path resolves into vault/; HF-07c the same calls
#          resolved inside data/ succeed (a hook refusing every dir_fd fails it)
#   HF-08  an unresolvable descriptor (a pipe) is refused by the hook
#   HF-09c CONTROL shutil.rmtree (dir_fd removal) works with no allowlist
#   HF-P1  A254 open route: os.open(..., dir_fd=) into vault/ is refused by
#          the OS where Landlock confines the Python thread (Bundle 24 PR 4,
#          decision 19); the open event carries no dir_fd, so the hook cannot.
#   HF-P1n PINNED, the same open WITHOUT Landlock (tools/oscage/no_landlock.py)
#          still reads -- the hook alone; when it stops reading, update A254.
#   HF-P2  PINNED, same route, fail-closed: shutil.rmtree inside an allowed
#          directory is refused under allowed_paths (as on master)
#   HL-01  os.link from vault/ refused, no link made; HL-01c link within data/
#   HB-01..HB-04  bytes open, os.open, remove, chmod of vault/ refused;
#          HB-05 a str path with a lone surrogate (a non-UTF-8 file name in
#          vault/) refused; HB-0xc the same on data/
#   HR-01  PYTHONPATH naming the project: a blocked file there is refused
#   HR-01b the same with allowed_paths beside the block (the first version
#          read it: an allowlist answered before the block was looked at)
#   HR-02  a file in a sibling of a root sharing its prefix is judged by the
#          allowlist, not exempted; HR-02b a blocked file there is refused
#   HR-03c CONTROL runtime reads skip the allowlist: stdlib and a PYTHONPATH
#          module import under allowed_paths ["./data"]
#   HR-04c CONTROL blocked_paths ["/"] beside allowed ["./data"]: imports work
#   HR-05  a blocked entry naming the root itself refuses the import
#   HI-01  mode "read": a local import works, its __pycache__ is refused
#          quietly, makedirs(exist_ok) of an existing dir does not raise
#   HI-02c allowlist ./data: import, __pycache__, tempfile, shutil.copy, glob,
#          os.walk, makedirs all work
#
# Kill table (each mutant applied alone, rebuilt, this suite run; observed
# 2026-12-03 as root, a build that embeds Python 3.13). A red set wider than
# the mutant's own arm is the shared "vault/ unchanged" check every HF arm
# reads: one call let through changes vault/ for the rest.
#   K1  chmod row removed from kPathEvents         HM-01 HF-01..HF-06 HB-04 HB-06
#   K2  listdir and scandir rows removed           HM-05 HM-06
#   K3  mkdir row removed                          HM-04 HF-01..HF-06 HI-01
#   K4  at_dir_fd ignores dir_fd                   HF-01..HF-06 HF-08 HL-01
#   K5  at_dir_fd refuses every dir_fd             HF-00 HF-07c HF-09c
#   K6  os.link source not judged                  HF-01..HF-06 HL-01
#   K7  audit_path skips bytes                     HB-01 HB-02 HB-03 HB-04 HB-06
#   K8  audit_path reads a str as UTF-8 only       HB-05
#   K9  runtime_root_of without the boundary       HR-02
#   K10 runtime reads skip the policy (old)        HR-01 HR-01b HR-05
#   K11 runtimeReadDenial applies ancestors too    HR-04c
#   K12 runtimeReadDenial skips the root itself    HR-05
#   K13 C++ policy allows every non-open event     HM-01..HM-08b HF-01..HF-06 HL-01
#                                                  HB-03 HB-04 HB-06 HI-01
#   K18 runtimeReadDenial lets an allowlist answer HR-01b
#       before the block (the first version)
# K9 and K11 survived the first version of this suite: HR-02 tested a blocked
# sibling, which the deny side refuses without the boundary, and HR-04c could
# not fail while the first runtimeReadDenial let any allowlist answer first --
# which is how that defect (K18) was found.
# Red first (observed, master 8b6904ee, one run): every subject arm fails --
# HI-01 too, because master's unjudged mkdir made data/__pycache__ under mode
# "read" -- and every control passes; the two PINNED arms pass on both.
# ============================================================
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB_OVERRIDE:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
source "$SCRIPT_DIR/../helpers/landlock.sh"
isolate_trust_store

PASS=0; FAIL=0; UNM=0
ok()  { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -8 | sed 's/^/       -> /'; }
unm() { UNM=$((UNM+1));  echo "  UNMEASURABLE [$1] $2"; }

W=$(mktemp -d "${TMPDIR:-/tmp}/naab_hookmeta_XXXXXX")
trap 'rm -rf "${W:?}"' EXIT
[ -x "$NAAB" ] || { echo "UNMEASURABLE: naab-lang not built at $NAAB"; exit 1; }

# The embedded executor is the subject; without it there is nothing to judge.
mkdir -p "$W/probe"
printf '{"version":"5.0","mode":"off"}\n' > "$W/probe/govern.json"
printf 'main { let v = <<python\n1+1\n>>\nprint(string(v)) }\n' > "$W/probe/p.naab"
if [ "$(cd "$W/probe" && timeout 60 "$NAAB" p.naab 2>/dev/null | tail -1)" != "2" ]; then
    echo "  UNMEASURABLE: embedded Python executor unavailable"
    echo "Results: 0 passed, 0 failed, 1 unmeasurable"
    exit 0
fi

# fixture DIR: data/ and vault/ each with s.txt, plus data/ok.txt
fixture() {
    rm -rf "${1:?}"; mkdir -p "$1/data" "$1/vault"
    echo VAULT > "$1/vault/s.txt"; echo DATA > "$1/data/s.txt"; echo OK > "$1/data/ok.txt"
}
# config DIR FILESYSTEM_JSON [SANDBOX]
config() {
    printf '{"version":"5.0","mode":"enforce","security":{"sandbox_level":"%s"},"languages":{"allowed":["python"]},"capabilities":{"filesystem":%s}}\n' \
        "${3:-standard}" "$2" > "$1/govern.json"
}
# run DIR PYTHON_BODY [ENV...] -> OUT, RC. The block's helper t() records each
# probe as NAME=ok[:value] | NAME=DENIED:gov | NAME=DENIED:os | NAME=ERR:Type.
run() {
    local d="$1" body="$2"; shift 2
    {
        printf 'main {\n  let r = <<python\nimport os, sys\nout = []\n'
        printf 'def t(name, fn):\n'
        printf '    try:\n        v = fn()\n        out.append(name + "=ok" + ("" if v is None else ":" + str(v)[:60]))\n'
        # shutil.rmtree re-raises with filename set, which hides the message
        # from str(e); the hook's text is still in e.args.
        printf '    except PermissionError as e:\n        out.append(name + "=DENIED:" + ("gov" if "Governance" in str(e) + repr(e.args) else "os"))\n'
        printf '    except Exception as e:\n        out.append(name + "=ERR:" + type(e).__name__)\n'
        printf '%s\n' "$body"
        printf '"\\n".join(out)\n>>\n  print(r)\n}\n'
    } > "$d/p.naab"
    # RUN_NOLL=1: run with Landlock removed (the control half of an arm).
    local -a pre=()
    [ -n "${RUN_NOLL:-}" ] && pre=(python3 "$LL_NOLL")
    RC=0; OUT=$(cd "$d" && env "$@" timeout 120 "${pre[@]}" "$NAAB" p.naab 2>&1) || RC=$?
}
res() { grep -m1 "^$1=" <<<"$OUT" | cut -d= -f2-; }
denied() { [ "$(res "$1")" = "DENIED:gov" ]; }
okres() { case "$(res "$1")" in ok*) return 0;; *) return 1;; esac; }

META_BODY='for tgt in ("vault", "data"):
    f = tgt + "/s.txt"
    t(tgt + ".chmod", lambda: os.chmod(f, 0o600))
    t(tgt + ".chown", lambda: os.chown(f, os.getuid(), os.getgid()))
    t(tgt + ".utime", lambda: os.utime(f, (1, 1)))
    t(tgt + ".mkdir", lambda: os.mkdir(tgt + "/newdir"))
    t(tgt + ".listdir", lambda: sorted(os.listdir(tgt)))
    t(tgt + ".scandir", lambda: sorted(e.name for e in os.scandir(tgt)))
    t(tgt + ".setxattr", lambda: os.setxattr(f, "user.naabset", b"1"))
    t(tgt + ".getxattr", lambda: os.getxattr(f, "user.naabkeep"))
    t(tgt + ".listxattr", lambda: os.listxattr(f))
    t(tgt + ".removexattr", lambda: os.removexattr(f, "user.naabkeep"))'

# xattrs on this filesystem? (needed for the xattr arms' observable)
XATTR=0
if python3 -c 'import os,sys; os.setxattr(sys.argv[1], "user.naabprobe", b"1")' "$W/probe/govern.json" 2>/dev/null; then XATTR=1; fi
prep_xattr() { [ "$XATTR" = 1 ] && python3 -c 'import os,sys
for f in sys.argv[1:]: os.setxattr(f, "user.naabkeep", b"K")' "$1/vault/s.txt" "$1/data/s.txt"; }
has_keep() { python3 -c 'import os,sys; sys.exit(0 if "user.naabkeep" in os.listxattr(sys.argv[1]) else 1)' "$1" 2>/dev/null; }

echo "=== metadata calls (A249) ==="
D="$W/m"; fixture "$D"; prep_xattr "$D"
# HM-00: no path policy -- every call on vault/ takes effect
config "$D" '{"mode":"write"}'
run "$D" "$META_BODY"
if [ "$(stat -c %a "$D/vault/s.txt")" = 600 ] && [ "$(stat -c %Y "$D/vault/s.txt")" = 1 ] && [ -d "$D/vault/newdir" ] \
   && okres vault.listdir && okres vault.chown; then
    ok "HM-00" "CONTROL: with nothing blocked, chmod, utime, mkdir, chown and listdir take effect on vault/"
else
    bad "HM-00" "CONTROL: the calls did not take effect with nothing blocked -- the probe cannot see a refusal" "$OUT"
fi
fixture "$D"; prep_xattr "$D"
config "$D" '{"mode":"write","blocked_paths":["./vault"]}'
run "$D" "$META_BODY"
VMODE=$(stat -c %a "$D/vault/s.txt"); VMT=$(stat -c %Y "$D/vault/s.txt")
pair() {  # ID CALL EFFECT_OK(0/1) DESCRIPTION
    if denied "vault.$2" && [ "$3" = 1 ]; then ok "$1" "$4: refused on vault/, no effect"
    else bad "$1" "$4: not refused on vault/ (or took effect)" "vault.$2=$(res "vault.$2")"; fi
    if okres "data.$2"; then ok "${1}c" "CONTROL: $4 on data/ succeeds"
    else bad "${1}c" "CONTROL: $4 on data/ did not succeed" "data.$2=$(res "data.$2")"; fi
}
pair HM-01 chmod "$([ "$VMODE" = 644 ] && echo 1 || echo 0)" "os.chmod"
pair HM-02 chown 1 "os.chown"
pair HM-03 utime "$([ "$VMT" != 1 ] && echo 1 || echo 0)" "os.utime"
pair HM-04 mkdir "$([ ! -e "$D/vault/newdir" ] && echo 1 || echo 0)" "os.mkdir"
pair HM-05 listdir 1 "os.listdir"
pair HM-06 scandir 1 "os.scandir"
if [ "$XATTR" = 1 ]; then
    pair HM-07 setxattr 1 "os.setxattr"
    pair HM-08 removexattr "$(has_keep "$D/vault/s.txt" && echo 1 || echo 0)" "os.removexattr"
    if denied vault.getxattr && denied vault.listxattr && okres data.listxattr; then
        ok "HM-08b" "os.getxattr and os.listxattr refused on vault/; listxattr on data/ succeeds"
    else bad "HM-08b" "xattr reads on vault/ not refused" "$(grep xattr <<<"$OUT")"; fi
else
    unm "HM-07" "this filesystem has no user xattrs: the xattr arms cannot observe anything"
fi

echo "=== dir_fd forms (A254), hard links (A255) ==="
D="$W/f"; fixture "$D"; echo X > "$D/data/x.txt"; mkdir -p "$D/data/tree/a/b"; echo T > "$D/data/tree/a/b/f"
config "$D" '{"mode":"write","blocked_paths":["./vault"]}'
run "$D" 'import shutil
fd = os.open("data", os.O_RDONLY)
out.append("FD=%d" % fd)
seen = []
sys.addaudithook(lambda e, a: seen.append((e, a)) if e in ("os.remove", "os.rename", "os.mkdir", "os.chmod", "os.utime", "os.link") else None)
# The pinned read first: on a build that lets the removes through, the file
# would be gone before it is read.
t("df.open.vault", lambda: os.read(os.open("../vault/s.txt", os.O_RDONLY, dir_fd=fd), 16).decode().strip())
t("df.remove.vault", lambda: os.remove("../vault/s.txt", dir_fd=fd))
t("df.rename.vault", lambda: os.rename("../vault/s.txt", "moved.txt", src_dir_fd=fd, dst_dir_fd=fd))
t("df.mkdir.vault", lambda: os.mkdir("../vault/newdir", dir_fd=fd))
t("df.chmod.vault", lambda: os.chmod("../vault/s.txt", 0o600, dir_fd=fd))
t("df.utime.vault", lambda: os.utime("../vault/s.txt", (1, 1), dir_fd=fd))
t("df.link.vault", lambda: os.link("../vault/s.txt", "h.txt", src_dir_fd=fd, dst_dir_fd=fd))
t("df.chmod.data", lambda: os.chmod("x.txt", 0o600, dir_fd=fd))
t("df.utime.data", lambda: os.utime("x.txt", (1, 1), dir_fd=fd))
t("df.mkdir.data", lambda: os.mkdir("sub", dir_fd=fd))
t("df.link.data", lambda: os.link("x.txt", "x2.txt", src_dir_fd=fd, dst_dir_fd=fd))
t("df.rename.data", lambda: os.rename("x.txt", "y.txt", src_dir_fd=fd, dst_dir_fd=fd))
t("df.remove.data", lambda: os.remove("y.txt", dir_fd=fd))
rfd, wfd = os.pipe()
t("df.pipe", lambda: os.remove("x", dir_fd=rfd))
t("df.rmtree.data", lambda: shutil.rmtree("data/tree"))
t("link.vault", lambda: os.link("vault/s.txt", "data/h2.txt"))
t("link.data", lambda: os.link("data/ok.txt", "data/h3.txt"))
for e, a in seen:
    if e in ("os.rename", "os.link"):
        out.append("EV %s %s %s" % (e, a[2], a[3]))
    else:
        out.append("EV %s %s" % (e, a[-1]))'
FD=$(grep -m1 '^FD=' <<<"$OUT" | cut -d= -f2)
evok() { grep -qx "EV $1 $2" <<<"$OUT"; }
if [ -n "$FD" ] && evok os.chmod "$FD" && evok os.utime "$FD" && evok os.mkdir "$FD" && evok os.remove "$FD" \
   && evok os.rename "$FD $FD" && evok os.link "$FD $FD"; then
    ok "HF-00" "chmod, utime, mkdir, remove carry dir_fd in the slot the hook reads; rename and link in slots 2 and 3"
else
    bad "HF-00" "an event's dir_fd is not where the hook's table reads it (CPython layout changed?)" "$(grep -E '^(FD|EV)' <<<"$OUT")"
fi
VAULT_INTACT=$([ "$(cat "$D/vault/s.txt" 2>/dev/null)" = VAULT ] && [ "$(stat -c %a "$D/vault/s.txt")" = 644 ] && echo 1 || echo 0)
i=1
for call in remove rename mkdir chmod utime link; do
    if denied "df.$call.vault" && [ "$VAULT_INTACT" = 1 ] && [ ! -e "$D/vault/newdir" ] && [ ! -e "$D/data/h.txt" ]; then
        ok "HF-0$i" "os.$call with dir_fd resolving into vault/ is refused; vault/ unchanged"
    else
        bad "HF-0$i" "os.$call with dir_fd resolving into vault/ was not refused (or vault/ changed)" "df.$call.vault=$(res "df.$call.vault")"
    fi
    i=$((i+1))
done
if okres df.chmod.data && okres df.utime.data && okres df.mkdir.data && okres df.link.data && okres df.rename.data \
   && okres df.remove.data && [ -d "$D/data/sub" ] && [ ! -e "$D/data/y.txt" ]; then
    ok "HF-07c" "CONTROL: the same dir_fd calls resolved inside data/ succeed"
else
    bad "HF-07c" "CONTROL: dir_fd calls inside data/ were refused -- the hook refuses every dir_fd" "$(grep '^df\..*\.data=' <<<"$OUT")"
fi
if denied df.pipe; then ok "HF-08" "a descriptor that is not a directory (a pipe) is refused by the hook"
else bad "HF-08" "a pipe descriptor was not refused by the hook" "df.pipe=$(res df.pipe)"; fi
if okres df.rmtree.data && [ ! -e "$D/data/tree" ]; then ok "HF-09c" "CONTROL: shutil.rmtree (dir_fd removal) works with no allowlist"
else bad "HF-09c" "CONTROL: shutil.rmtree failed with no allowlist" "df.rmtree.data=$(res df.rmtree.data)"; fi
LLABI="$(ll_abi "$NAAB")"
if [ -z "$LLABI" ]; then
    unm "HF-P1" "this kernel has no Landlock: the confined Python thread is not measurable here"
elif [ "$(res df.open.vault)" = "DENIED:os" ]; then
    ok "HF-P1" "os.open(..., dir_fd=) into vault/ is refused by the OS: the Python thread is confined (A254, Bundle 24 PR 4)"
else
    bad "HF-P1" "os.open(..., dir_fd=) into vault/ was not refused by the OS" "df.open.vault=$(res df.open.vault)"
fi
if denied link.vault && [ ! -e "$D/data/h2.txt" ] && [ "$(cat "$D/vault/s.txt")" = VAULT ]; then
    ok "HL-01" "os.link from vault/ into data/ is refused; no link made (A255)"
else
    bad "HL-01" "a hard link to a blocked file was made" "link.vault=$(res link.vault)"
fi
if okres link.data && [ -e "$D/data/h3.txt" ]; then ok "HL-01c" "CONTROL: a link within data/ is made"
else bad "HL-01c" "CONTROL: a link within data/ was refused" "link.data=$(res link.data)"; fi
D="$W/fn"; fixture "$D"
config "$D" '{"mode":"write","blocked_paths":["./vault"]}'
if ll_control_usable "$NAAB"; then
    RUN_NOLL=1 run "$D" 'fd = os.open("data", os.O_RDONLY)
t("df.open.vault", lambda: os.read(os.open("../vault/s.txt", os.O_RDONLY, dir_fd=fd), 16).decode().strip())'
    if [ "$(res df.open.vault)" = "ok:VAULT" ]; then
        ok "HF-P1n" "PINNED (A254, open route, no Landlock): os.open(..., dir_fd=) still reads vault/ -- the hook alone cannot see dir_fd"
    else
        bad "HF-P1n" "PINNED route changed without Landlock: os.open(..., dir_fd=) no longer reads vault/ -- update A254 and this arm" "df.open.vault=$(res df.open.vault) rc=$RC"
    fi
else
    unm "HF-P1n" "the no-Landlock control does not run here (tools/oscage/no_landlock.py)"
fi

D="$W/f2"; fixture "$D"; mkdir -p "$D/data/tree/a/b"
config "$D" '{"mode":"write","allowed_paths":["./data"]}'
run "$D" 'import shutil
t("rmtree.allowlist", lambda: shutil.rmtree("data/tree"))'
if [ "$(res rmtree.allowlist)" = "DENIED:gov" ] && [ -d "$D/data/tree" ]; then
    ok "HF-P2" "PINNED (A254, open route, fail-closed): shutil.rmtree inside allowed ./data is refused under allowed_paths, as on master"
else
    bad "HF-P2" "PINNED route changed: rmtree under allowed_paths no longer refused -- update A254 and this arm" "rmtree.allowlist=$(res rmtree.allowlist)"
fi

echo "=== bytes and undecodable paths (A256) ==="
D="$W/b"; fixture "$D"
NAME_FF=$(printf 'n\xff.txt')
echo SURR > "$D/vault/$NAME_FF"; echo SURRD > "$D/data/$NAME_FF"
config "$D" '{"mode":"write","blocked_paths":["./vault"]}'
run "$D" 'for tgt in ("vault", "data"):
    t("b.open." + tgt, lambda: open((tgt + "/s.txt").encode()).read().strip())
    t("b.osopen." + tgt, lambda: os.read(os.open((tgt + "/s.txt").encode(), os.O_RDONLY), 16).decode().strip())
    t("b.chmod." + tgt, lambda: os.chmod((tgt + "/s.txt").encode(), 0o640))
    t("s.surrogate." + tgt, lambda: open(tgt + "/n\udcff.txt").read().strip())
t("b.remove.vault", lambda: os.remove(b"vault/s.txt"))
t("b.remove.data", lambda: os.remove(b"data/ok.txt"))'
bpair() {  # ID PROBE DESCRIPTION
    if denied "$2.vault"; then ok "$1" "$3 of vault/ refused"
    else bad "$1" "$3 of vault/ not refused" "$2.vault=$(res "$2.vault")"; fi
    if okres "$2.data"; then ok "${1}c" "CONTROL: $3 of data/ succeeds"
    else bad "${1}c" "CONTROL: $3 of data/ did not succeed" "$2.data=$(res "$2.data")"; fi
}
bpair HB-01 b.open "open(bytes)"
bpair HB-02 b.osopen "os.open(bytes)"
bpair HB-03 b.remove "os.remove(bytes)"
bpair HB-04 b.chmod "os.chmod(bytes)"
bpair HB-05 s.surrogate "open() of a non-UTF-8 name (a str with a lone surrogate)"
if [ -e "$D/vault/s.txt" ] && [ "$(stat -c %a "$D/vault/s.txt")" = 644 ]; then ok "HB-06" "vault/s.txt still present and unchanged"
else bad "HB-06" "vault/s.txt was removed or changed through a bytes path"; fi

echo "=== the interpreter's own runtime (carve-out) ==="
R="$W/r"; mkdir -p "$R"
P="$R/proj"; fixture "$P"; mkdir -p "$R/projx/vault" "$R/lib"
echo VAULTX > "$R/projx/vault/s.txt"; echo OTHER > "$R/projx/other.txt"; printf 'VALUE = 41\n' > "$R/lib/libmod.py"
config "$P" "{\"mode\":\"write\",\"blocked_paths\":[\"./vault\",\"$R/projx/vault\"]}" elevated
# Absolute paths are built inside the block from its working directory, so
# no shell path is interpolated into Python source.
run "$P" 'A = os.path.abspath
t("root.vault", lambda: open(A("vault/s.txt")).read().strip())
t("sibling.vault", lambda: open(A("../projx/vault/s.txt")).read().strip())
t("root.data", lambda: open(A("data/s.txt")).read().strip())' PYTHONPATH="$P"
if denied root.vault && okres root.data; then ok "HR-01" "PYTHONPATH naming the project does not exempt its blocked file (data/ beside it reads)"
else bad "HR-01" "a blocked file under a PYTHONPATH root was read" "root.vault=$(res root.vault) root.data=$(res root.data)"; fi
if denied sibling.vault; then ok "HR-02b" "a blocked file in the root's prefix sibling is refused"
else bad "HR-02b" "the prefix sibling's blocked file was read" "sibling.vault=$(res sibling.vault)"; fi

config "$P" '{"mode":"write","allowed_paths":["./data"],"blocked_paths":["./vault"]}' elevated
run "$P" 'A = os.path.abspath
t("root.vault", lambda: open(A("vault/s.txt")).read().strip())
t("root.data", lambda: open(A("data/s.txt")).read().strip())
t("sibling.other", lambda: open(A("../projx/other.txt")).read().strip())' PYTHONPATH="$P"
if denied root.vault && okres root.data; then ok "HR-01b" "with allowed_paths beside the block, a blocked file under a PYTHONPATH root is still refused"
else bad "HR-01b" "a blocked file under a root was read while allowed_paths was set" "root.vault=$(res root.vault) root.data=$(res root.data)"; fi
if denied sibling.other; then ok "HR-02" "a file in a directory sharing the root's prefix (projx) is judged by the allowlist, not exempted as runtime"
else bad "HR-02" "a file outside the allowlist in the root's prefix sibling was read" "sibling.other=$(res sibling.other)"; fi

config "$P" '{"mode":"write","allowed_paths":["./data"]}'
run "$P" 't("imp.stdlib", lambda: [__import__(m).__name__ for m in ("json", "decimal", "sqlite3", "csv")])
t("imp.lib", lambda: __import__("libmod").VALUE)
t("read.data", lambda: open("data/ok.txt").read().strip())' PYTHONPATH="$R/lib"
if okres imp.stdlib && [ "$(res imp.lib)" = "ok:41" ] && okres read.data; then
    ok "HR-03c" "CONTROL: under allowed_paths [./data], stdlib and a PYTHONPATH module import (runtime reads skip the allowlist)"
else
    bad "HR-03c" "CONTROL: an import was refused under an allowlist" "$(grep -E '^(imp|read)\.' <<<"$OUT")"
fi

config "$P" '{"mode":"write","allowed_paths":["./data"],"blocked_paths":["/"]}'
run "$P" 't("pre", lambda: [m for m in ("fractions", "difflib", "statistics") if m in sys.modules])
t("imp.stdlib", lambda: [__import__(m).__name__ for m in ("fractions", "difflib", "statistics")])
t("read.data", lambda: open("data/ok.txt").read().strip())
t("read.vault", lambda: open("vault/s.txt").read().strip())'
if [ "$(res pre)" != "ok:[]" ]; then
    unm "HR-04c" "the modules were already loaded, so the import read nothing from disk: $(res pre)"
elif okres imp.stdlib && okres read.data && denied read.vault; then
    ok "HR-04c" "CONTROL: blocked_paths [/] beside allowed [./data]: fresh imports read from disk, data/ reads, vault/ refused"
else
    bad "HR-04c" "CONTROL: the block-/-allow-data shape broke imports or let vault/ through" "$(grep -E '^(imp|read)\.' <<<"$OUT")"
fi

config "$P" "{\"mode\":\"write\",\"blocked_paths\":[\"$R/lib\"]}"
run "$P" 't("imp.lib", lambda: __import__("libmod").VALUE)' PYTHONPATH="$R/lib"
case "$(res imp.lib)" in
    ok*) bad "HR-05" "a blocked entry naming the root itself did not refuse the import" "imp.lib=$(res imp.lib)" ;;
    *)   ok "HR-05" "a blocked entry naming the PYTHONPATH root itself refuses its module (fails closed): $(res imp.lib)" ;;
esac

echo "=== what ordinary code does (os.mkdir left out by #311) ==="
D="$W/i"; fixture "$D"; printf 'X = 7\n' > "$D/data/localmod.py"
config "$D" '{"mode":"read"}'
run "$D" 't("imp.local", lambda: (sys.path.insert(0, os.path.abspath("data")), __import__("localmod").X)[1])
t("makedirs.exist", lambda: os.makedirs("data", exist_ok=True))'
if [ "$(res imp.local)" = "ok:7" ] && okres makedirs.exist && [ ! -e "$D/data/__pycache__" ]; then
    ok "HI-01" "mode read: a local import works, its __pycache__ is not written, makedirs(exist_ok) of data/ does not raise"
else
    bad "HI-01" "mode read broke an ordinary operation" "$(grep -E '^(imp|makedirs)\.' <<<"$OUT"); pycache=$([ -e "$D/data/__pycache__" ] && echo present || echo absent)"
fi
fixture "$D"; printf 'X = 7\n' > "$D/data/localmod.py"
config "$D" '{"mode":"write","allowed_paths":["./data"]}'
run "$D" 'import tempfile, shutil, glob
t("imp.local", lambda: (sys.path.insert(0, os.path.abspath("data")), __import__("localmod").X)[1])
t("mkdtemp", lambda: os.path.isdir(tempfile.mkdtemp(dir="data")))
t("makedirs.new", lambda: os.makedirs("data/a/b", exist_ok=True))
t("makedirs.again", lambda: os.makedirs("data/a/b", exist_ok=True))
t("copy", lambda: shutil.copy("data/ok.txt", "data/copy.txt"))
t("glob", lambda: len(glob.glob("data/*")))
t("walk", lambda: len(list(os.walk("data"))))'
if [ "$(res imp.local)" = "ok:7" ] && [ "$(res mkdtemp)" = "ok:True" ] && okres makedirs.new && okres makedirs.again \
   && okres copy && okres glob && okres walk && [ -d "$D/data/__pycache__" ]; then
    ok "HI-02c" "CONTROL: under allowed [./data] import, __pycache__, tempfile, makedirs, shutil.copy, glob and os.walk work"
else
    bad "HI-02c" "an ordinary operation inside an allowed directory was refused" "$(grep -E '^(imp|mkdtemp|makedirs|copy|glob|walk)' <<<"$OUT")"
fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $UNM unmeasurable"
[ "$FAIL" -eq 0 ]
