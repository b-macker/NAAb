#!/usr/bin/env python3
"""What the written requirements in real instruction files become under NAAb.

Report only. Two steps:

  measure.py fetch OUT_DIR [--limit N]
      Collects instruction files (CLAUDE.md, AGENTS.md, GEMINI.md, gemini.md,
      .cursorrules, .github/copilot-instructions.md) from the tarballs of npm
      packages, found by a fixed list of registry searches ranked by the
      registry's popularity score. Only those files are kept, under
      OUT_DIR/files/, one per distinct content (SHA-256); the tarball is read
      in memory and dropped. OUT_DIR must be outside the repository: the files
      belong to their authors and are never committed (the Semgrep rule).

  measure.py fetch-pypi OUT_DIR [--limit N] [--seed S] [--since DATE]
      A seeded random sample of PyPI projects (the simple index, sorted, then
      sampled); of those whose newest sdist was uploaded since DATE, the same
      instruction files from the sdist. Source distributions usually hold
      every file the project tracks.

  measure.py measure IN_DIR [--gov PATH] [--json]
      Puts each file in a scratch project as CLAUDE.md (the reader reads
      every instruction file the same way), with project_context on, and asks
      `naab-gov context file:CLAUDE.md --json` what each line became. Prints
      COUNTS only: files, lines by status, extractions by category, and the
      shapes of the lines no pattern read. Never a line of text.

Exit: 0 a report, 2 UNMEASURABLE (no files, or the planted control is not
read as expected), 4 usage. The control is a file holding "Never use ruby" and
"Always run the tests.": it must give one blocked language and one line not
recognised, or the instrument is not measuring the reader.

The status test is NAAb's own (classifyEnforcement()); which lines count as
requirements is a screened word test (looksLikeRequirement()), so the "not
recognised" count is a lead, not a verdict on any document.
"""
import argparse
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import urllib.parse
import urllib.request

INSTRUCTION_NAMES = {
    "claude.md": "CLAUDE.md",
    "agents.md": "AGENTS.md",
    "gemini.md": "GEMINI.md",
    ".cursorrules": ".cursorrules",
    "copilot-instructions.md": "copilot-instructions.md",
}
# Fixed and printed with every report, so the sample can be redrawn.
QUERIES = ["claude", "agent", "mcp", "cursor", "llm", "ai", "cli", "sdk",
           "typescript", "react", "server", "framework", "plugin", "tool", "api"]
REGISTRY = "https://registry.npmjs.org"
MAX_TARBALL = 25 * 1024 * 1024
MAX_FILE = 1024 * 1024
UA = {"User-Agent": "naab-requirement-status-measure"}


def get(url, limit):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read(limit + 1)
    if len(data) > limit:
        raise ValueError("too large")
    return data


def kind_of(member_name):
    """The instruction-file kind of a tarball member, or None. Only near the
    package root: package/NAME or package/.github/NAME."""
    parts = member_name.split("/")
    if len(parts) < 2 or len(parts) > 3 or ".." in parts:
        return None
    if len(parts) == 3 and parts[1] != ".github":
        return None
    base = parts[-1].lower()
    if base == "copilot-instructions.md" and len(parts) != 3:
        return None
    return INSTRUCTION_NAMES.get(base)


def cmd_fetch(a):
    out = os.path.abspath(a.out_dir)
    # Not inside any git work tree: the files belong to their authors and are
    # never committed. Asked of the nearest existing folder.
    probe = out
    while not os.path.isdir(probe) and os.path.dirname(probe) != probe:
        probe = os.path.dirname(probe)
    r = subprocess.run(["git", "-C", probe, "rev-parse", "--is-inside-work-tree"],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip() == "true":
        print("measure.py: OUT_DIR is inside a git work tree; the files are never committed", file=sys.stderr)
        return 4
    os.makedirs(os.path.join(out, "files"), exist_ok=True)
    names = []
    seen = set()
    for q in QUERIES:
        url = f"{REGISTRY}/-/v1/search?text={urllib.parse.quote(q)}&size=250&popularity=1.0&quality=0.0&maintenance=0.0"
        try:
            d = json.loads(get(url, 8 * 1024 * 1024))
        except Exception as e:
            print(f"search {q}: {type(e).__name__}", file=sys.stderr)
            continue
        for o in d.get("objects", []):
            n = o.get("package", {}).get("name")
            if n and n not in seen:
                seen.add(n)
                names.append(n)
    names = names[: a.limit]
    index = open(os.path.join(out, "index.jsonl"), "a", encoding="utf-8")
    got = fails = 0
    for i, n in enumerate(names):
        try:
            meta = json.loads(get(f"{REGISTRY}/{urllib.parse.quote(n, safe='@')}/latest", 4 * 1024 * 1024))
            tb = meta.get("dist", {}).get("tarball", "")
            if not tb.startswith(REGISTRY + "/"):
                continue
            data = get(tb, MAX_TARBALL)
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
                for m in t:
                    if not m.isfile() or m.size > MAX_FILE:
                        continue
                    k = kind_of(m.name)
                    if not k:
                        continue
                    f = t.extractfile(m)
                    if f is None:
                        continue
                    body = f.read(MAX_FILE + 1)
                    h = hashlib.sha256(body).hexdigest()
                    p = os.path.join(out, "files", h)
                    if not os.path.exists(p):
                        with open(p, "wb") as w:
                            w.write(body)
                        got += 1
                    index.write(json.dumps({"sha256": h, "kind": k, "package": n}) + "\n")
        except Exception:
            fails += 1
        if (i + 1) % 100 == 0:
            print(f"  {i + 1}/{len(names)} packages, {got} distinct files", file=sys.stderr)
    index.close()
    print(f"packages searched {len(names)}, distinct instruction files {got}, packages unreadable {fails}")
    return 0


def cmd_fetch_pypi(a):
    """A seeded random sample of PyPI projects; of those whose newest sdist
    was uploaded in or after --since, the instruction files in the sdist."""
    import random
    out = os.path.abspath(a.out_dir)
    probe = out
    while not os.path.isdir(probe) and os.path.dirname(probe) != probe:
        probe = os.path.dirname(probe)
    r = subprocess.run(["git", "-C", probe, "rev-parse", "--is-inside-work-tree"],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip() == "true":
        print("measure.py: OUT_DIR is inside a git work tree; the files are never committed", file=sys.stderr)
        return 4
    os.makedirs(os.path.join(out, "files"), exist_ok=True)
    req = urllib.request.Request("https://pypi.org/simple/",
                                 headers=dict(UA, Accept="application/vnd.pypi.simple.v1+json"))
    with urllib.request.urlopen(req, timeout=120) as resp:
        projects = [p["name"] for p in json.loads(resp.read()).get("projects", [])]
    projects.sort()
    rng = random.Random(a.seed)
    sample = rng.sample(projects, min(a.limit, len(projects)))
    index = open(os.path.join(out, "index.jsonl"), "a", encoding="utf-8")
    recent = got = fails = 0
    for i, n in enumerate(sample):
        try:
            meta = json.loads(get(f"https://pypi.org/pypi/{urllib.parse.quote(n)}/json", 16 * 1024 * 1024))
            sd = [u for u in meta.get("urls", []) if u.get("packagetype") == "sdist"
                  and u.get("url", "").startswith("https://files.pythonhosted.org/")
                  and u.get("filename", "").endswith(".tar.gz")]
            if not sd or sd[0].get("upload_time", "") < a.since:
                continue
            recent += 1
            data = get(sd[0]["url"], MAX_TARBALL)
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
                for m in t:
                    if not m.isfile() or m.size > MAX_FILE:
                        continue
                    k = kind_of(m.name)
                    if not k:
                        continue
                    f = t.extractfile(m)
                    if f is None:
                        continue
                    body = f.read(MAX_FILE + 1)
                    h = hashlib.sha256(body).hexdigest()
                    path = os.path.join(out, "files", h)
                    if not os.path.exists(path):
                        with open(path, "wb") as w:
                            w.write(body)
                        got += 1
                    index.write(json.dumps({"sha256": h, "kind": k, "package": "pypi:" + n}) + "\n")
        except Exception:
            fails += 1
        if (i + 1) % 500 == 0:
            print(f"  {i + 1}/{len(sample)} projects, {recent} recent, {got} distinct files", file=sys.stderr)
    index.close()
    print(f"projects sampled {len(sample)} (seed {a.seed}), with an sdist since {a.since} {recent}, "
          f"distinct instruction files {got}, unreadable {fails}")
    return 0


REQ_SHAPES = [
    ("backticked code", re.compile(r"`[^`]+`")),
    ("a call written name()", re.compile(r"\b[A-Za-z_][\w.]*\(\)")),
    ("names a language", re.compile(r"\b(python|javascript|typescript|node|ruby|go|golang|rust|php|shell|bash|c\+\+|c#|java)\b", re.I)),
    ("about tests", re.compile(r"\btests?\b|\btesting\b", re.I)),
    ("about commits or git", re.compile(r"\bcommit|\bgit\b|\bpush\b|\bbranch", re.I)),
]


def classify_lines(gov, text):
    """naab-gov context's extractions for TEXT placed as CLAUDE.md."""
    with tempfile.TemporaryDirectory(prefix="naab_reqm_") as d:
        with open(os.path.join(d, "CLAUDE.md"), "wb") as f:
            f.write(text)
        cfg = {"version": "5.0", "mode": "enforce", "security": {"sandbox_level": "elevated"},
               "project_context": {"enabled": True}}
        with open(os.path.join(d, "govern.json"), "w", encoding="utf-8") as f:
            json.dump(cfg, f)
        env = dict(os.environ, NAAB_TRUST_STORE_DIR=os.path.join(d, "no-trust"))
        r = subprocess.run([gov, "context", "file:CLAUDE.md", "--json"], cwd=d, env=env,
                           stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
        if r.returncode != 0:
            return None
        try:
            return json.loads(r.stdout)["project_context"].get("extractions", [])
        except Exception:
            return None


def cmd_measure(a):
    gov = os.path.abspath(a.gov)   # naab-gov runs from a temporary directory
    control = b"# Rules\n- Never use ruby\n- Always run the tests.\n"
    xs = classify_lines(gov, control)
    ok = xs is not None and \
        sum(1 for x in xs if x.get("category") == "language" and x.get("maps_to") == "languages.blocked") == 1 and \
        sum(1 for x in xs if x.get("enforcement") == "not_recognised") == 1
    if not ok:
        print("UNMEASURABLE: the planted control was not read as expected (one blocked language, one line not recognised)")
        return 2
    fdir = os.path.join(a.in_dir, "files")
    files = sorted(os.listdir(fdir)) if os.path.isdir(fdir) else []
    if not files:
        print("UNMEASURABLE: no files to measure")
        return 2
    kinds = {}
    idx = os.path.join(a.in_dir, "index.jsonl")
    if os.path.exists(idx):
        for line in open(idx, encoding="utf-8", errors="replace"):
            try:
                o = json.loads(line)
                kinds.setdefault(o["sha256"], o["kind"])
            except Exception:
                pass
    status = {}
    category = {}
    by_kind = {}
    shapes = {s: 0 for s, _ in REQ_SHAPES}
    shapes["none of these"] = 0
    measured = unreadable = with_req = with_rule = 0
    ban_shapes = {}
    # A318: why a ban a line asked for was not written, and the settings
    # naab-gov context points to (hints and patch-check proposals)
    not_written = {}
    pointers = {}
    for h in files:
        body = open(os.path.join(fdir, h), "rb").read()
        xs = classify_lines(gov, body)
        if xs is None:
            unreadable += 1
            continue
        measured += 1
        k = kinds.get(h, "unknown")
        bk = by_kind.setdefault(k, {"files": 0, "lines": 0})
        bk["files"] += 1
        if xs:
            with_req += 1
        if any(x.get("enforcement") in ("enforced", "partial") for x in xs):
            with_rule += 1
        raw = body.decode("utf-8", "replace").split("\n")
        for x in xs:
            if x.get("category") == "banned" and 0 < x.get("line", 0) <= len(raw):
                ln = raw[x["line"] - 1]
                shape = "written as a call, dotted or in backticks" if \
                    re.search(r"`[^`]+`|\b[A-Za-z_][\w]*\.[A-Za-z_]\w*|\b[A-Za-z_]\w*\(\)", ln) else "plain words only"
                ban_shapes[shape] = ban_shapes.get(shape, 0) + 1
            st = x.get("enforcement", "-")
            status[st] = status.get(st, 0) + 1
            reason = x.get("enforcement_reason", "")
            if reason.startswith("no rule written: "):
                k = ("scoped" if "scoped" in reason else "tool" if "command-line tool" in reason
                     else "kind of thing" if "kind of thing" in reason else "other")
                not_written[k] = not_written.get(k, 0) + 1
            q = x.get("questions", {})
            for kind, key in (("hint", "hint"), ("proposal", "proposal")):
                if q.get(key):
                    name = kind + " " + q[key].get("setting", "-")
                    pointers[name] = pointers.get(name, 0) + 1
            c = x.get("category", "-")
            category[c] = category.get(c, 0) + 1
            bk["lines"] += 1
            if st == "not_recognised":
                # The raw line: naab-gov context's text is filtered (printable
                # ASCII since A318; before it, a backtick read "?", which hid
                # every backticked span from this count).
                ln = x.get("line", 0)
                raw_lines = body.decode("utf-8", "replace").split("\n")
                t = raw_lines[ln - 1] if 0 < ln <= len(raw_lines) else x.get("directive", "")
                hit = False
                for s, rx in REQ_SHAPES:
                    if rx.search(t):
                        shapes[s] += 1
                        hit = True
                if not hit:
                    shapes["none of these"] += 1
    rep = {
        "source": "npm registry tarballs, searches " + ",".join(QUERIES) + " ranked by popularity",
        "files_distinct": len(files), "files_measured": measured, "files_unreadable": unreadable,
        "files_with_any_requirement_line": with_req, "files_with_a_refusing_rule": with_rule,
        "lines_by_status": dict(sorted(status.items())),
        "extractions_by_category": dict(sorted(category.items())),
        "files_and_lines_by_kind": dict(sorted(by_kind.items())),
        "not_recognised_lines_by_shape": shapes,
        "ban_lines_by_shape": ban_shapes,
        "bans_not_written_by_reason": dict(sorted(not_written.items())),
        "settings_pointed_to": dict(sorted(pointers.items())),
    }
    if a.json:
        print(json.dumps(rep, indent=1))
    else:
        for k, v in rep.items():
            print(f"{k}: {v}")
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd")
    f = sub.add_parser("fetch")
    f.add_argument("out_dir")
    f.add_argument("--limit", type=int, default=1500)
    fp = sub.add_parser("fetch-pypi")
    fp.add_argument("out_dir")
    fp.add_argument("--limit", type=int, default=6000)
    fp.add_argument("--seed", type=int, default=20261213)
    fp.add_argument("--since", default="2026-01-01")
    m = sub.add_parser("measure")
    m.add_argument("in_dir")
    m.add_argument("--gov", default=os.path.join(os.path.dirname(__file__), "..", "..", "build", "naab-gov"))
    m.add_argument("--json", action="store_true")
    a = p.parse_args()
    if a.cmd == "fetch":
        return cmd_fetch(a)
    if a.cmd == "fetch-pypi":
        return cmd_fetch_pypi(a)
    if a.cmd == "measure":
        return cmd_measure(a)
    p.print_usage(sys.stderr)
    return 4


if __name__ == "__main__":
    sys.exit(main())
