#!/usr/bin/env bash
# test_release_publisher.sh -- one job publishes a release, last, with everything
#
# A180: on a v* tag, supply-chain.yml's "Attach SBOM to release" step created
# and PUBLISHED the release seconds after the push, and release.yml added the
# notes and the four packages only when its builds passed. v2.0.2's page was
# public for 26 minutes with neither, and v2.0.0's build failed and left a
# published page with no notes and no packages. Now release.yml builds, signs
# and attests everything, and its "Create GitHub Release" job publishes once,
# after every other job. This pins that shape by reading the workflow files:
#
#   RL-01  exactly one step in .github/workflows creates or edits a release:
#          release.yml, job create-release
#   RL-02  create-release needs every other job of release.yml
#   RL-03  every file it publishes is uploaded, at the artifact root, by a job
#          of release.yml, and it downloads every artifact
#   RL-04  the published files are the 17 v2.0.2 shipped (observed through
#          GitHub's API): the four packages and their checksums, the signed
#          binary with its checksums, signature and certificate, the SBOM in
#          three forms, the provenance file -- and, from the first release
#          after v2.0.4 on, the Linux download that needs nothing installed and
#          codebase_qa as an app, each for two processors, with its checksum;
#          the same two for Windows (A394), and codebase_qa for a Mac (A401)
#   RL-05  only create-release may write repository contents, and every job of
#          every workflow declares its token permissions (an unset block gets
#          the repository default, which can be write)
#   RL-06  in release.yml only the signing job gets an OIDC token (keyless
#          cosign needs one; nothing else does)
#   RL-07  the step that takes the notes, run on this tree and the version it
#          declares, gives notes GitHub keeps whole (A359: 2.0.3's were 243,000
#          characters, and the page would have stopped at 125,000, inside an
#          entry, without a word)
#   RL-08  the same step on small changelogs: a short minor line is published
#          whole; one that does not fit, as the version's own section; a section
#          that does not fit, up to the end of its upgrade notes with a link;
#          and one without upgrade notes refuses
#   RL-09  the same step refuses a tag the tree does not declare, and a version
#          with no section
#   RL-10  scripts/sign-artifacts.sh, called as release.yml calls it with a
#          stand-in for cosign, writes checksums that hold beside the file in
#          another directory; CONTROL: not for a changed file (A371: 2.0.3's and
#          2.0.4's named build/naab-lang, so `sha256sum -c` failed for everyone)
#   RL-C1..C5  CONTROLS: each check above, run on a planted copy of the
#          workflows, reports the planted fault
#   RL-C6  CONTROL: the size check reports notes that would be cut
#
# Kill table, RL-07..RL-09 (each mutant run by hand on a copy, 2026-12-23):
#   master's release.yml (the whole minor line always)     RL-07 RL-08
#   release_notes.py: no limit                             RL-07 RL-08
#   ... no fall back to the version's own section          RL-08
#   ... the minor line never published whole               RL-08
#   ... the short form not ended at the upgrade notes      RL-07 RL-08
#   ... cut at the limit instead of refusing               RL-08
#   ... no link in the short form                          RL-08
#   ... a version with no section takes another's          RL-09
#   release.yml: a tag the tree does not declare goes on   RL-09
# RL-10 (2026-12-26): the script as 2.0.4 used it, and either of the two sums
#   written with the path                                  RL-10
#
#
# Vocabulary (screened): a step counts as publishing when it `uses:` one of
# the release actions named in RELEASE_USES, or its `run:` calls `gh release
# create|upload|edit|delete` or a `/repos/.../releases` API path. A release
# made some other way is not seen -- the list bounds what this can find.
# Not checked: that a run of the workflow does what the file says. The first
# real run is the next tag.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
WF="${RL_WORKFLOWS:-$REPO/.github/workflows}"
PASS=0; FAIL=0; UNM=0
pass() { PASS=$((PASS+1)); echo "  PASS [$1] $2"; }
fail() { FAIL=$((FAIL+1)); echo "  FAIL [$1] $2"; [ -n "${3:-}" ] && printf '%s\n' "$3" | head -12 | sed 's/^/       -> /'; }
unm()  { UNM=$((UNM+1));   echo "  UNMEASURABLE [$1] $2"; }

echo "=== one job publishes a release, last, with everything (A180) ==="
if ! python3 -c 'import yaml' 2>/dev/null; then
    # build-windows' MSYS2 Python has no PyYAML (observed: the first run of
    # this suite there read 1 unmeasurable). The subject is the workflow
    # files, the same text on every runner, and Build & Test, the non-root
    # run and build-linux measure it; as test_vendored_patches.sh does, the
    # Windows job says so and passes. Anywhere else a missing PyYAML fails.
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*)
            echo "  test_release_publisher.sh: SKIPPED (no PyYAML in the MSYS2 Python; the workflow files are the same text everywhere and the Linux jobs measure this)"
            exit 0 ;;
    esac
    unm RL-00 "python3 with PyYAML is needed to read the workflow files -- UNMEASURABLE, not a pass"
    echo "=== Results: 0 passed, 0 failed, 1 unmeasurable ==="; exit 1
fi
W=$(mktemp -d "${TMPDIR:-/tmp}/naab_rl_XXXXXX"); trap 'rm -rf "$W"' EXIT

cat > "$W/check.py" <<'PY'
# Prints one line per fact the suite asserts on. Reads files only.
import fnmatch, glob, os, re, sys
import yaml

RELEASE_USES = ("softprops/action-gh-release", "ncipollo/release-action",
                "actions/create-release", "actions/upload-release-asset",
                "svenstaro/upload-release-action")
RUN_PAT = re.compile(r"\bgh\s+release\s+(create|upload|edit|delete)\b|/repos/\S*/releases\b")

def load(path):
    with open(path, encoding="utf-8") as fh:
        return yaml.safe_load(fh)

def norm(p):
    if p is None:
        return None
    if isinstance(p, str):          # read-all / write-all
        return {"*": p}
    return dict(p)

wf = sys.argv[1]
out = []
for path in sorted(glob.glob(os.path.join(wf, "*.yml")) + glob.glob(os.path.join(wf, "*.yaml"))):
    name = os.path.basename(path)
    d = load(path) or {}
    top = norm(d.get("permissions"))
    for jn, j in (d.get("jobs") or {}).items():
        j = j or {}
        jp = norm(j["permissions"]) if "permissions" in j else top
        if jp is None:
            out.append(f"UNSET {name}:{jn}")
        else:
            if jp.get("*") == "write-all" or jp.get("contents") == "write":
                out.append(f"WRITE {name}:{jn}")
            if jp.get("*") == "write-all" or jp.get("id-token") == "write":
                out.append(f"IDTOKEN {name}:{jn}")
        for i, s in enumerate(j.get("steps") or []):
            uses = str(s.get("uses") or "")
            run = str(s.get("run") or "")
            if uses.startswith(RELEASE_USES) or RUN_PAT.search(run):
                out.append(f"PUBLISHER {name}:{jn}:{s.get('name', i)}")

rel_path = os.path.join(wf, "release.yml")
rel = load(rel_path) if os.path.exists(rel_path) else {}
jobs = rel.get("jobs") or {}
cr = jobs.get("create-release")
if cr is None:
    out.append("NO-CREATE-RELEASE")
else:
    needs = cr.get("needs") or []
    needs = [needs] if isinstance(needs, str) else list(needs)
    for jn in jobs:
        if jn != "create-release" and jn not in needs:
            out.append(f"NEEDS-MISSING {jn}")
    uploaded = []
    for jn, j in jobs.items():
        for s in (j or {}).get("steps") or []:
            if str(s.get("uses") or "").startswith("actions/upload-artifact"):
                paths = [p.strip() for p in str((s.get("with") or {}).get("path", "")).split("\n") if p.strip()]
                if len({os.path.dirname(p) for p in paths}) > 1:
                    out.append(f"UPLOAD-NESTED {jn}")      # would not land at the download root
                uploaded += [os.path.basename(p) for p in paths]
    steps = cr.get("steps") or []
    pub = [s for s in steps if str(s.get("uses") or "").startswith("softprops/action-gh-release")]
    dl = [s for s in steps if str(s.get("uses") or "").startswith("actions/download-artifact")]
    if not any(str((s.get("with") or {}).get("merge-multiple", "")).lower() == "true"
               and not (s.get("with") or {}).get("name") and not (s.get("with") or {}).get("pattern")
               for s in dl):
        out.append("DOWNLOAD-PARTIAL")
    names = []
    for s in pub:
        names += [x.strip() for x in str((s.get("with") or {}).get("files", "")).split("\n") if x.strip()]
    for n in names:
        if not any(fnmatch.fnmatch(n, u) for u in uploaded):
            out.append(f"UNBUILT {n}")
    out.append("ASSETS " + " ".join(sorted(names)))
print("\n".join(out))
PY

check() { python3 "$W/check.py" "$1" 2>&1; }
OUT=$(check "$WF"); RC=$?
if [ "$RC" -ne 0 ]; then
    fail RL-00 "the checker did not run" "$OUT"
    echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="; exit 1
fi

# --- the subject ---------------------------------------------------------
PUB=$(grep '^PUBLISHER ' <<<"$OUT" || true)
if [ "$(grep -c . <<<"$PUB")" -eq 1 ] && grep -q '^PUBLISHER release.yml:create-release:' <<<"$PUB"; then
    pass RL-01 "one step publishes: $(sed 's/^PUBLISHER //' <<<"$PUB")"
else
    fail RL-01 "release-publishing steps are not exactly release.yml's create-release" "${PUB:-(none found)}"
fi

BAD=$(grep -E '^(NEEDS-MISSING|NO-CREATE-RELEASE)' <<<"$OUT" || true)
if [ -z "$BAD" ]; then pass RL-02 "create-release needs every other job of release.yml"
else fail RL-02 "create-release can run before a job it should wait for" "$BAD"; fi

BAD=$(grep -E '^(UNBUILT|UPLOAD-NESTED|DOWNLOAD-PARTIAL)' <<<"$OUT" || true)
if [ -z "$BAD" ]; then pass RL-03 "every published file is uploaded at an artifact root, and every artifact is downloaded"
else fail RL-03 "a published file is not built, or would not be found" "$BAD"; fi

EXPECTED="codebase_qa-linux-aarch64 codebase_qa-linux-aarch64.sha256 codebase_qa-linux-x86_64 codebase_qa-linux-x86_64.sha256 codebase_qa-macos-arm64 codebase_qa-macos-arm64.sha256 codebase_qa-windows-x86_64.exe codebase_qa-windows-x86_64.exe.sha256 naab-lang naab-lang.pem naab-lang.sha256 naab-lang.sha512 naab-lang.sig naab-linux-aarch64-portable.tar.gz naab-linux-aarch64-portable.tar.gz.sha256 naab-linux-aarch64.tar.gz naab-linux-aarch64.tar.gz.sha256 naab-linux-x86_64-portable.tar.gz naab-linux-x86_64-portable.tar.gz.sha256 naab-linux-x86_64.tar.gz naab-linux-x86_64.tar.gz.sha256 naab-macos-arm64.tar.gz naab-macos-arm64.tar.gz.sha256 naab-sbom.cdx.json naab-sbom.spdx.json naab-sbom.txt naab-windows-x86_64-portable.zip naab-windows-x86_64-portable.zip.sha256 naab-windows-x86_64.zip naab-windows-x86_64.zip.sha256 provenance.json"
GOT=$(sed -n 's/^ASSETS //p' <<<"$OUT")
if [ "$GOT" = "$EXPECTED" ]; then pass RL-04 "the 17 files v2.0.2 shipped and the 14 added since are published"
else fail RL-04 "the published files are not the expected ones" "$(diff <(tr ' ' '\n' <<<"$EXPECTED") <(tr ' ' '\n' <<<"$GOT"))"; fi

WRITE=$(grep '^WRITE ' <<<"$OUT" || true); UNSET=$(grep '^UNSET ' <<<"$OUT" || true)
if [ "$WRITE" = "WRITE release.yml:create-release" ] && [ -z "$UNSET" ]; then
    pass RL-05 "only create-release may write contents, and every job declares its permissions"
else
    fail RL-05 "another job may write contents, or a job's permissions are unset" "${WRITE}${WRITE:+$'\n'}${UNSET}"
fi

IDT=$(grep '^IDTOKEN release.yml:' <<<"$OUT" || true)
if [ "$IDT" = "IDTOKEN release.yml:sign" ]; then pass RL-06 "in release.yml only the signing job gets an OIDC token"
else fail RL-06 "release.yml's OIDC token is not limited to the signing job" "${IDT:-(no job has one)}"; fi

# --- the notes: the workflow's own step, run on a tree ------------------------
# GitHub keeps 125,000 characters; the action adds its list of merged pull
# requests after ours, so the notes must leave it room (release_notes.py LIMIT).
python3 - "$WF/release.yml" > "$W/notes_step.sh" <<'PY'
import sys, yaml
with open(sys.argv[1], encoding="utf-8") as fh: y = yaml.safe_load(fh)
steps = y["jobs"]["create-release"]["steps"]
hit = [s["run"] for s in steps if "release-notes.md" in str(s.get("run") or "")]
if len(hit) != 1: sys.exit("expected one step writing release-notes.md, found %d" % len(hit))
sys.stdout.write(hit[0])
PY
take_notes() {  # take_notes NAME CHANGELOG TAG -> runs the step; NOTES, NRC, NERR
    local d="$W/notes_$1"; rm -rf "$d"; mkdir -p "$d/src/.github"
    cp "$REPO/CMakeLists.txt" "$d/src/"; cp -r "$REPO/.github/scripts" "$d/src/.github/"
    cp "$2" "$d/src/CHANGELOG.md"
    NERR=$(cd "$d" && GITHUB_REF_NAME="$3" bash -e "$W/notes_step.sh" 2>&1); NRC=$?
    NOTES="$d/release-notes.md"
}
fits() {  # fits FILE -> why its text would not reach the page whole, or nothing
    python3 - "$1" <<'PY'
import sys
t = open(sys.argv[1], encoding="utf-8").read()
n = len(t.encode("utf-16-le")) // 2
if not t.strip(): print("the notes are empty")
elif n > 100000: print("%d characters: GitHub keeps 125,000 with its own list added" % n)
PY
}
V=$(sed -n '/project(naab_lang/,/)/ s/^[[:space:]]*VERSION \([^[:space:])]*\).*/\1/p' "$REPO/CMakeLists.txt")
if [ -z "$V" ] || [ ! -s "$W/notes_step.sh" ]; then
    fail RL-07 "no step writes release-notes.md, or no declared version" "version: ${V:-none}"
else
    take_notes tree "$REPO/CHANGELOG.md" "v$V"
    if [ "$NRC" -eq 0 ]; then WHY=$(fits "$NOTES"); else WHY="the step exited $NRC: $NERR"; fi
    if [ -z "$WHY" ]; then pass RL-07 "v$V's notes reach the page whole ($NERR)"
    else fail RL-07 "v$V's release page would not carry its notes whole" "$WHY"; fi

    # Changelogs for the declared version: a short minor line, a long section
    # with upgrade notes, a long one without, and one with no section for it.
    python3 - "$W" "$V" <<'PY'
import sys
w, v = sys.argv[1], sys.argv[2]
minor = ".".join(v.split("-")[0].split(".")[:2])
older, other = minor + ".0-old", "0.0.1"
def entry(tag, n):
    return "### Fixed\n" + "".join("- %s entry %04d %s\n" % (tag, i, "x" * 80) for i in range(n)) + "\n"
up = "### Upgrading from before\n- UPGRADE-NOTE\n\n"
def doc(own):
    return ("# Changelog\n\n## [Unreleased]\n\nNOT-RELEASED\n\n"
            "## [%s] - 2026-01-02\n\nINTRO-TEXT\n\n%s"
            "## [%s] - 2026-01-01\n\n%s"
            "## [%s] - 2025-01-01\n\nOTHER-LINE\n" % (v, own, older, entry("OLDER", 3), other))
def put(name, text):
    with open("%s/%s.md" % (w, name), "w", encoding="utf-8", newline="") as fh: fh.write(text)
put("cl_short", doc(up + entry("OWN", 3)))
put("cl_mid", doc(up + entry("OWN", 900)).replace("OLDER entry 0002", "OLDER entry 0002 " + "y" * 20000))
put("cl_long", doc(up + entry("OWN", 1500)))
put("cl_noup", doc(entry("OWN", 1500)))
put("cl_none", "# Changelog\n\n## [Unreleased]\n\n## [%s] - 2025-01-01\n\nOTHER-LINE\n" % other)
PY
    has() { grep -qF -- "$1" "$NOTES"; }
    BAD=""
    take_notes short "$W/cl_short.md" "v$V"
    if [ "$NRC" -ne 0 ] || ! has 'OWN entry 0002' || ! has 'OLDER entry 0002' \
        || has NOT-RELEASED || has OTHER-LINE; then BAD+="a short minor line is not published whole (rc=$NRC $NERR)"$'\n'; fi
    take_notes mid "$W/cl_mid.md" "v$V"
    if [ "$NRC" -ne 0 ] || ! has 'OWN entry 0899' || has 'OLDER entry'; then
        BAD+="a line that does not fit is not cut to the version's own section (rc=$NRC $NERR)"$'\n'; fi
    take_notes long "$W/cl_long.md" "v$V"
    if [ "$NRC" -ne 0 ] || [ -n "$(fits "$NOTES")" ] || ! has INTRO-TEXT || ! has UPGRADE-NOTE \
        || has 'OWN entry' || has 'OLDER entry' || ! has "/blob/v$V/CHANGELOG.md"; then
        BAD+="a long section is not published up to its upgrade notes, with a link (rc=$NRC $NERR)"$'\n'; fi
    take_notes noup "$W/cl_noup.md" "v$V"
    if [ "$NRC" -eq 0 ] || ! grep -qF "no '### Upgrading' part" <<<"$NERR"; then
        BAD+="a long section without upgrade notes is not refused (rc=$NRC $NERR)"$'\n'; fi
    if [ -z "$BAD" ]; then pass RL-08 "a short line whole, else the version's section, else that up to its upgrade notes with a link, else refused"
    else fail RL-08 "the wrong part of the changelog is published" "$BAD"; fi

    BAD=""
    take_notes tag "$W/cl_short.md" "v0.0.1"
    if [ "$NRC" -eq 0 ] || ! grep -qF 'CMakeLists.txt declares' <<<"$NERR"; then BAD+="a tag the tree does not declare (rc=$NRC $NERR)"$'\n'; fi
    take_notes none "$W/cl_none.md" "v$V"
    if [ "$NRC" -eq 0 ] || ! grep -qF "no section for $V" <<<"$NERR"; then BAD+="a version with no section (rc=$NRC $NERR)"$'\n'; fi
    if [ -z "$BAD" ]; then pass RL-09 "a tag the tree does not declare, and a version with no section, are refused"
    else fail RL-09 "a release would be published for the wrong version" "$BAD"; fi

    if grep -qF 'GitHub keeps' <<<"$(fits "$W/cl_long.md")"; then pass RL-C6 "CONTROL: notes that would be cut are reported"
    else fail RL-C6 "CONTROL: notes over GitHub's limit are not reported"; fi
fi

# --- RL-10: the signed file's checksums hold where a user has them ----------
mkdir -p "$W/sign/build" "$W/sign/bin" "$W/user"
cat > "$W/sign/bin/cosign" <<'SH'
#!/bin/sh
# Stand-in: writes the two files a signing makes, and accepts any verification.
for a in "$@"; do case "$a" in --output-*=*) echo stand-in > "${a#*=}" ;; esac; done
echo "stand-in cosign"
SH
chmod +x "$W/sign/bin/cosign"; echo "a program" > "$W/sign/build/naab-lang"
OUT=$(cd "$W/sign" && PATH="$W/sign/bin:$PATH" SIGN_METHOD=cosign bash "${RL_SIGN:-$REPO/scripts/sign-artifacts.sh}" build/naab-lang 2>&1); RC=$?
cp "$W/sign/build/"naab-lang* "$W/user/" 2>/dev/null
sums() { (cd "$W/user" && sha256sum -c naab-lang.sha256 && sha512sum -c naab-lang.sha512) >/dev/null 2>&1 && echo hold || echo "do not hold"; }
BESIDE=$(sums); echo changed >> "$W/user/naab-lang"; CHANGED=$(sums)
if [ "$RC" = 0 ] && [ -s "$W/user/naab-lang.sig" ] && [ "$BESIDE" = hold ] && [ "$CHANGED" = "do not hold" ]; then
    pass RL-10 "the signed file's checksums hold beside it in another directory, and not for a changed file"
else fail RL-10 "a user cannot check the signed file" "exit $RC; beside the file they $BESIDE, for a changed file they $CHANGED"$'\n'"$(cat "$W/user/naab-lang.sha256" 2>&1)"$'\n'"$OUT"; fi

# --- controls: each check reports a planted fault ---------------------------
plant() {   # plant NAME PYTHON-SNIPPET -> a copy of the workflows with the fault
    local d="$W/$1"; rm -rf "$d"; cp -r "$WF" "$d"
    python3 - "$d" "$2" <<'PY' || return 1
import sys, yaml
d, snippet = sys.argv[1], sys.argv[2]
def load(n):
    with open(f"{d}/{n}", encoding="utf-8") as fh: return yaml.safe_load(fh)
def save(n, y):
    with open(f"{d}/{n}", "w", encoding="utf-8") as fh: yaml.safe_dump(y, fh, sort_keys=False)
exec(snippet)
PY
    echo "$d"
}
control() {  # control ID LINE-REGEX DESCRIPTION NAME SNIPPET
    local d out
    if ! d=$(plant "$4" "$5"); then fail "$1" "could not plant: $3"; return; fi
    out=$(check "$d")
    if grep -qE "$2" <<<"$out"; then pass "$1" "CONTROL: $3 is reported"
    else fail "$1" "CONTROL: $3 is not reported" "$out"; fi
}
control RL-C1 '^PUBLISHER supply-chain.yml:' "a release action in supply-chain.yml" c1 '
y = load("supply-chain.yml"); j = next(iter(y["jobs"].values()))
j["steps"].append({"name": "planted", "uses": "softprops/action-gh-release@v2", "with": {"files": "x"}})
save("supply-chain.yml", y)'
control RL-C2 '^PUBLISHER ci.yml:' "a gh release upload in a run step of ci.yml" c2 '
y = load("ci.yml"); j = next(iter(y["jobs"].values()))
j["steps"].append({"name": "planted", "run": "gh release upload v9.9.9 build/x"})
save("ci.yml", y)'
control RL-C3 '^NEEDS-MISSING sign$' "create-release not waiting for the signing job" c3 '
y = load("release.yml"); y["jobs"]["create-release"]["needs"] = [n for n in y["jobs"]["create-release"]["needs"] if n != "sign"]
save("release.yml", y)'
control RL-C4 '^UNBUILT planted.txt$' "a published file nothing uploads" c4 '
y = load("release.yml")
for s in y["jobs"]["create-release"]["steps"]:
    if str(s.get("uses","")).startswith("softprops/action-gh-release"): s["with"]["files"] += "planted.txt\n"
save("release.yml", y)'
control RL-C5 '^(UNSET windows.yml:|WRITE ci.yml:)' "a workflow with no permissions block, or a job that may write" c5 '
y = load("windows.yml"); y.pop("permissions", None); save("windows.yml", y)
y = load("ci.yml"); y["permissions"] = {"contents": "write"}; save("ci.yml", y)'

echo ""
echo "=== Results: $PASS passed, $FAIL failed, $UNM unmeasurable ==="
[ "$FAIL" -eq 0 ] && [ "$UNM" -eq 0 ]
