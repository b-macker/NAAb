#!/usr/bin/env python3
"""Facts the documents and web pages state, checked against the source and the binary.

  doc_facts.py links FILE...        every relative link and anchor resolves
  doc_facts.py api BIN DOC          every function DOC lists exists, and none is missing
  doc_facts.py scores ROOT          the score table, the template and the scorer agree
  doc_facts.py page-table ROOT      the policy builder's settings are the template's
  doc_facts.py page-lists ROOT BIN  the pages' module, language and flag names exist
  doc_facts.py page-json PAGE DIR   write each JSON block of a page to DIR/N.json

Prints one line per problem, and `checked N` last. Exit 0 when there was none.
"""
import html
import json
import os
import re
import subprocess
import sys
import tempfile

problems, checked = [], 0


def read(*parts):
    with open(os.path.join(*parts), encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r\n", "\n")


def anchors(text):
    found = set(re.findall(r'(?:id|name)="([^"]+)"', text))
    for h in re.findall(r"^#{1,6}\s+(.*)$", re.sub(r"```.*?```", "", text, flags=re.S), flags=re.M):
        h = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", h).replace("`", "").strip().lower()
        found.add(re.sub(r"\s", "-", re.sub(r"[^\w\s-]", "", h)))
    return found


def links(files):
    global checked
    for path in files:
        text = re.sub(r"```.*?```|<script.*?</script>", "", read(path), flags=re.S)
        for m in re.finditer(r'\]\(([^)\s]+)\)|(?:href|src)="([^"]+)"', text):
            url = m.group(1) or m.group(2)
            if re.match(r"\w+:", url):
                continue
            checked += 1
            name, _, anchor = url.partition("#")
            target = os.path.normpath(os.path.join(os.path.dirname(path), name)) if name else path
            if not os.path.exists(target):
                problems.append(f"{path}: {url} does not exist")
            elif anchor and target.endswith((".md", ".html")) and anchor not in anchors(read(target)):
                problems.append(f"{path}: {url} has no such heading")


def run(binary, source):
    with tempfile.TemporaryDirectory(prefix="naab_facts_") as d:
        with open(os.path.join(d, "a.naab"), "w", encoding="utf-8") as f:
            f.write(source)
        return subprocess.run([binary, "a.naab", "--no-governance"], cwd=d, stdin=subprocess.DEVNULL,
                              env=dict(os.environ, HOME=d), capture_output=True, timeout=60
                              ).stdout.decode("utf-8", "replace")


def module_functions(root):
    """{module: functions} from each module's hasFunction()."""
    found = {}
    for name in os.listdir(os.path.join(root, "src/stdlib")):
        text = read(root, "src/stdlib", name) if name.endswith(".cpp") else ""
        for cls, body in re.findall(r"bool (\w+)Module::hasFunction\([^)]*\)[^{]*\{(.*?)\n\}", text, flags=re.S):
            found[cls.lower()] = set(re.findall(r'"(\w+)"', body))
    return found


def api(binary, doc):
    """A listed function is called with nothing: an unknown one says so."""
    global checked
    listed, module = {}, None
    for line in read(doc).split("\n"):
        m = re.match(r"## Module: (\w+)", line)
        if m:
            module = m.group(1)
            listed[module] = []
        elif module:
            m = re.match(r"\|((?:,? ?`[\w.]+(?:\([^`]*\))?`)+)\s*\|", line)
            if m:
                listed[module] += re.findall(r"`(?:%s\.)?(\w+)" % module, m.group(1))
    waits = {"exit", "sleep", "read_line", "read_all", "input", "readline"}
    source = "".join(f"use {m}\n" for m in listed) + "main {\n"
    names = [f"{m}.{f}" for m in listed for f in listed[m] if f not in waits]
    for n in names:
        source += (f'  try {{ {n}()\n print("HAS {n}") }} catch (e) {{ if string(e).lower().contains("unknown") '
                   f'{{ print("NOT {n}") }} else {{ print("HAS {n}") }} }}\n')
    out = run(binary, source + "}\n")
    for n in names:
        checked += 1
        if f"HAS {n}\n" not in out:
            problems.append(f"{n} is listed, and the binary {'has no such function' if f'NOT {n}' in out else 'did not answer'}")
    for m, functions in module_functions(os.path.join(os.path.dirname(doc), "..")).items():
        if m in listed:
            for f in sorted(functions - set(listed[m])):
                checked += 1
                if f"HAS {m}.{f}\n" in run(binary, f'use {m}\nmain {{ try {{ {m}.{f}()\n print("HAS {m}.{f}") }} catch (e) {{ '
                                                   f'if !string(e).lower().contains("unknown") {{ print("HAS {m}.{f}") }} }} }}\n'):
                    problems.append(f"{m}.{f} exists and is not listed")


def scores(root):
    global checked
    table = json.loads(read(root, "govern-template.json"))["polyglot_optimization"]["task_language_matrix"]
    known = set(re.findall(r'return "(\w+)";', re.search(
        r"::taskIntentToCategory\(TaskIntent intent\) const.*?\n\}", read(root, "src/analyzer/language_scorer.cpp"), flags=re.S).group(0)))
    page = read(root, "docs/polyglot/task_language_matrix.md")
    languages = re.findall(r"`(\w+)`", re.search(r"^\| Task .*$", page, flags=re.M).group(0))
    for task, row in table.items():
        checked += 1
        if task not in known:
            problems.append(f"govern-template.json scores {task}, which the check never looks up")
        cells = " | ".join(str(row[l]["score"]) if l in row else "" for l in languages)
        if f"| `{task}` | {cells} |" not in page:
            problems.append(f"task_language_matrix.md differs from the template on {task}")


def dig(value, path):
    for key in path.split("."):
        if not isinstance(value, dict) or key not in value:
            return False
        value = value[key]
    return True


def page_table(root):
    global checked
    table = json.loads(re.search(r'id="builder-table">(.*?)</script>', read(root, "docs/governance.html"), flags=re.S).group(1))
    template = json.loads(read(root, "govern-template.json"))
    paths = {p for preset in table["presets"].values() for p in list(preset["levels"]) + list(preset["values"])}

    def walk(v):
        if isinstance(v, dict):
            for k, x in v.items():
                if k == "path" and isinstance(x, str):
                    paths.add(x)
                walk(x)
        elif isinstance(v, list):
            if v and isinstance(v[0], str) and re.fullmatch(r"\w+(\.\w+)+", v[0]):
                paths.add(v[0])
            for x in v:
                walk(x)
    walk(table["sections"])
    for p in sorted(paths):
        checked += 1
        if not dig(template, p.split(":")[-1] if p.count(":") == 0 else p.split(":")[0]):
            problems.append(f"the builder offers {p}, which govern-template.json does not have")


def page_lists(root, binary):
    global checked
    pages = read(root, "docs/index.html") + read(root, "docs/governance.html")
    text = html.unescape(re.sub(r"<[^>]+>", " ", re.sub(r"<(script|style).*?</\1>", "", pages, flags=re.S)))
    source = "".join(read(root, "src/cli", n) for n in os.listdir(os.path.join(root, "src/cli")) if n.endswith(".cpp"))
    for flag in sorted(set(re.findall(r"(?<![\w-])--[a-z][a-z-]+", text))):
        checked += 1
        if f'"{flag}' not in source and flag not in ("--recursive",):
            problems.append(f"the pages name {flag}, which no command reads")
    table = json.loads(re.search(r'id="builder-table">(.*?)</script>', read(root, "docs/governance.html"), flags=re.S).group(1))
    gov = json.loads(subprocess.run([binary, "languages"], capture_output=True, timeout=30).stdout.decode())
    known = {n for l in gov for n in [l["canonical"], *l.get("aliases", [])]}
    for name, _ in table["languages"]:
        checked += 1
        if name not in known:
            problems.append(f"the builder offers the language {name}, which naab-gov does not know")


def page_json(page, out):
    global checked
    for block in re.findall(r"<pre[^>]*>(.*?)</pre>", read(page), flags=re.S):
        text = html.unescape(re.sub(r"<[^>]+>", "", block)).strip()
        if text.startswith("{"):
            with open(os.path.join(out, f"{checked}.json"), "w", encoding="utf-8") as f:
                f.write(text)
            checked += 1


if __name__ == "__main__":
    command, args = sys.argv[1], sys.argv[2:]
    if command == "links":
        links(args)
    else:
        {"api": api, "scores": scores, "page-table": page_table, "page-lists": page_lists, "page-json": page_json}[command](*args)
    for p in problems:
        print("  " + p)
    print("checked", checked)
    sys.exit(1 if problems or not checked else 0)
