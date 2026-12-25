#!/usr/bin/env python3
"""Run every ```naab block of the given documents and check what it promises.

  doc_examples.py --naab BIN [--verbose] DOC.md...

A block that starts with `// NAME.naab` is also that file, and every block of the
document runs beside it. A block without main{} is wrapped in one. It must exit 0, and each `// Output: X`
comment must be printed, in order, as a line of its own (or as consecutive
lines, for a value printed on one). A plain fence after a line that ends in
"prints:" or "Output:" is the output of the ```naab block above it, whole. An HTML
comment on the line before the block says otherwise:

  <!-- example: error -->        it must fail
  <!-- example: needs THING -->  not run: it needs something no CI machine has
  <!-- example: not run: WHY --> the same, for any other reason
  <!-- example: Python inside NAAb --> run where NAAb loads the machine's Python

A block in a language this machine cannot run is skipped, by a probe per language.

A ```json block whose top-level keys are govern.json sections is loaded as one, and
a key the engine does not read or that changes nothing fails it. `...` in a block
means it is an outline, and it is skipped.
Prints one line per block that fails, and the counts per document. Exit 0 when
nothing failed, 1 when something did, 2 when the interpreter does not work.
"""
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile

PYTHON_INSIDE = False       # set in main(), from `naab-lang version`
TOP = re.compile(r"^\s*(use|import|export|struct|enum|interface|fn|function|func|def|async\s+fn|main)\b")
MARK = re.compile(r"^\s*<!--\s*example:\s*(.*?)\s*-->\s*$")
PRINTS = re.compile(r"(prints|output)\W*:\W*$", re.I)
PROBE = {
    "python": "1 + 1", "javascript": "1 + 1", "sql": "select 1 as a", "shell": "echo 1",
    "ruby": "1 + 1", "php": "echo 1;", "node": "1 + 1", "typescript": "1 + 1", "go": "1 + 1",
    "rust": "1 + 1", "cpp": "1 + 1", "csharp": "1 + 1", "nim": "echo 1", "zig": "1 + 1", "julia": "1 + 1",
}
ALIAS = {"py": "python", "js": "javascript", "sqlite": "sql", "sh": "shell", "bash": "shell", "rb": "ruby",
         "ts": "typescript", "golang": "go", "c++": "cpp", "cxx": "cpp", "cs": "csharp"}


def blocks(path, language="naab"):
    """(line, marker, source) of every block in that language; fences may be indented."""
    found, current, marker, said = [], None, "", ""
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            line = line.replace("\r\n", "\n")
            fence = re.match(r"^(\s*)(`{3,})\s*([\w+-]*)", line)
            if current is None:
                m = MARK.match(line)
                if m:
                    marker = m.group(1)
                elif fence:
                    is_output = not fence.group(3) and PRINTS.search(said) and found
                    current = [number, fence.group(3).lower(), fence.group(2), fence.group(1), [], marker]
                    marker = ""
                elif line.strip():
                    marker, said = "", line.strip()
            elif line.strip().startswith(current[2]) and not line.strip().strip("`"):
                if current[1] == language:
                    found.append((current[0], current[5], "".join(current[4]), []))
                    said = ""
                elif is_output and language == "naab":
                    found[-1][3].extend(l.rstrip() for l in "".join(current[4]).splitlines())
                current = None
            else:
                indent = current[3]
                current[4].append(line[len(indent):] if line.startswith(indent) else line)
    return found


def program(source):
    """The block as a program: statements outside main{} go into one."""
    if re.search(r"^\s*(export\s+)?main\s*(\(\s*\))?\s*\{", source, re.M):
        return source
    top, body, depth, in_top = [], [], 0, False
    for line in source.splitlines(True):
        if depth == 0:
            in_top = bool(TOP.match(line)) or (in_top and not line.strip())
        (top if in_top else body).append(line)
        if not line.strip().startswith("//"):
            depth = max(0, depth + line.count("{") - line.count("}"))
    return "".join(top) + "\nmain {\n" + "".join(body) + "\n}\n"


def named(source):
    m = re.match(r"\s*//\s*([\w./-]+\.naab)\b", source)
    return m.group(1) if m and not m.group(1).startswith((".", "/")) and ".." not in m.group(1) else None


def run(naab, text, timeout=60, files=None):
    with tempfile.TemporaryDirectory(prefix="naab_doc_") as work:
        for name, body in (files or {}).items():
            os.makedirs(os.path.dirname(os.path.join(work, name)) or work, exist_ok=True)
            with open(os.path.join(work, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(body)
        with open(os.path.join(work, "example.naab"), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        env = dict(os.environ, NAAB_TRUST_STORE_DIR=os.path.join(work, "no-keys"), HOME=work, USERPROFILE=work)
        try:
            r = subprocess.run([naab, "example.naab", "--no-governance"], cwd=work, env=env,
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return None, "", "timed out"
    out = r.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
    return r.returncode, out, r.stderr.decode("utf-8", "replace")


def govern_config(source, sections):
    """The block as a govern.json, or None when it is some other JSON."""
    text = source.strip()
    try:
        data = json.loads(text)
    except ValueError:
        try:
            data = json.loads("{" + text.rstrip(",") + "}")      # an inner fragment
        except ValueError:
            return None
    if not isinstance(data, dict) or not data or not set(data) <= sections:
        return None
    return dict({"version": "4.0", "mode": "enforce"}, **data)


def judge_config(naab, job):
    path, line, marker, data = job
    if isinstance(data.get("telemetry"), dict) and "webhook_url" in data["telemetry"]:
        data["telemetry"]["webhook_url"] = "https://127.0.0.1:9/"      # an example never sends anything
    if marker.startswith(("needs", "not run")):
        return "skip", path, line, marker
    with tempfile.TemporaryDirectory(prefix="naab_doc_") as work:
        for name, body in (("govern.json", json.dumps(data)), ("example.naab", "main { print(1) }\n")):
            with open(os.path.join(work, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(body)
        env = dict(os.environ, NAAB_TRUST_STORE_DIR=os.path.join(work, "no-keys"), HOME=work, USERPROFILE=work)
        env.update({name: "x" for name in re.findall(r'"\w+_env": "(\w+)"', json.dumps(data))})
        r = subprocess.run([naab, "--lint-only", "example.naab"], cwd=work, env=env, stdin=subprocess.DEVNULL,
                           capture_output=True, timeout=60)
    text = (r.stdout + r.stderr).decode("utf-8", "replace")
    if "Loaded:" not in text:
        return "FAIL", path, line, f"does not load, exit {r.returncode}: " + text.strip()[:120]
    bad = [l.strip() for l in text.splitlines()
           if re.search(r"has no effect|Unknown key|is not read|nothing enforces|unknown enforcement level", l, re.I)]
    return ("FAIL", path, line, bad[0]) if bad else ("ok", path, line, "")


def languages(source):
    return {ALIAS.get(t.lower(), t.lower()) for t in re.findall(r"<<\s*([A-Za-z+]+)", source)}


def promised(source):
    return [m.group(1).strip() for m in re.finditer(r"//\s*Output:\s*(.+)$", source, re.M)]


def judge(naab, usable, files, job):
    path, line, marker, source, whole = job
    if marker.startswith(("needs", "not run")):
        return "skip", path, line, marker
    if marker == "Python inside NAAb":
        if not PYTHON_INSIDE:
            return "skip", path, line, "Python is a separate program here"
        marker = ""
    missing = sorted(l for l in languages(source) if usable.get(l) is False)
    if missing:
        return "skip", path, line, "cannot run here: " + ", ".join(missing)
    code, out, err = run(naab, program(source), files=files[path])
    text = re.sub(r"\x1b\[[0-9;]*m", "", out + err)
    if marker == "error":
        if code:
            return "ok", path, line, ""
        return "FAIL", path, line, "marked as an error, and it ran"
    if marker:
        return "FAIL", path, line, f"unknown marker: {marker}"
    if code != 0:
        why = [l.strip() for l in text.splitlines() if re.search(r"error", l, re.I)]
        return "FAIL", path, line, f"exit {code}: " + (why[0] if why else text.strip()[-160:])
    lines, at = [l.rstrip() for l in out.splitlines()], 0
    for want in promised(source):
        while at < len(lines) and lines[at].strip() != want:
            at += 1
        if at == len(lines):
            return "FAIL", path, line, f"does not print '{want}'"
        at += 1
    if whole and "\n".join(l.rstrip() for l in out.splitlines()).strip() != "\n".join(whole).strip():
        return "FAIL", path, line, "prints something other than the output shown below it"
    return "ok", path, line, ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--naab", required=True)
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("docs", nargs="+")
    a = ap.parse_args()
    naab = os.path.abspath(a.naab)
    code, out, _ = run(naab, 'main { print("ready") }\n')
    if code != 0 or "ready" not in out:
        print("UNMEASURABLE: the interpreter does not run a one-line program")
        return 2
    global PYTHON_INSIDE
    where = subprocess.run([naab, "version"], capture_output=True, timeout=60, stdin=subprocess.DEVNULL).stdout
    PYTHON_INSIDE = b"Python blocks: inside NAAb" in where
    jobs = [(d, line, marker, src, whole) for d in a.docs for line, marker, src, whole in blocks(d)]
    template = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "govern-template.json")
    with open(template, encoding="utf-8") as f:
        sections = {k for k in json.load(f) if not k.startswith("_")}
    configs = [(d, line, marker, data) for d in a.docs for line, marker, src, _ in blocks(d, "json")
               for data in [govern_config(src, sections)] if data]
    files = {}
    for d, _, _, src, _ in jobs:
        files.setdefault(d, {})
        if named(src):
            files[d][named(src)] = src
    used = set().union(*(languages(j[3]) for j in jobs)) if jobs else set()
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        def probe(lang):
            if lang not in PROBE:
                return lang, None
            got = run(naab, f"main {{\n    let r = <<{lang}\n{PROBE[lang]}\n    >>\n    print(\"R=\" + r)\n}}\n")
            return lang, got[0] == 0 and re.search(r"^R=(\[.*1.*\]|[12])\s*$", got[1], re.M) is not None
        usable = dict(pool.map(probe, sorted(used)))
        results = list(pool.map(lambda j: judge(naab, usable, files, j), jobs))
        results += pool.map(lambda j: judge_config(naab, j), configs)
    counts = {}
    for verdict, path, line, why in results:
        c = counts.setdefault(path, {"ok": 0, "FAIL": 0, "skip": 0})
        c[verdict] += 1
        if verdict == "FAIL" or (a.verbose and verdict == "skip"):
            print(f"  {verdict} {path}:{line} {why}"[:230].encode("ascii", "replace").decode())
    for path, c in counts.items():
        print(f"DOC {path} ok={c['ok']} fail={c['FAIL']} skip={c['skip']}")
    cannot = sorted(l for l, ok in usable.items() if ok is False)
    print("CANNOT_RUN " + (",".join(cannot) or "none"))
    return 1 if any(r[0] == "FAIL" for r in results) else 0


if __name__ == "__main__":
    sys.exit(main())
