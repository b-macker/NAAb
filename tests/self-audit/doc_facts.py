#!/usr/bin/env python3
"""Facts the documents and web pages state, checked against the source and the binary.

  doc_facts.py links FILE...        every relative link and anchor resolves
  doc_facts.py api BIN DOC          every function DOC lists exists, and none is missing
  doc_facts.py scores ROOT          the score table, the template and the scorer agree
  doc_facts.py page-table ROOT      the policy builder's settings are the template's
  doc_facts.py page-lists ROOT BIN  the pages' language, flag and download names exist, and
                                    the front page counts languages and modules right
  doc_facts.py page-json PAGE DIR   write each govern.json a page shows to DIR/N.json
  doc_facts.py page-map ROOT        the front page's chart is tools/protmap/baseline.json
  doc_facts.py page-runs ROOT BIN   every program and command the front page shows does
                                    what the page says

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


def page_data(root):
    """docs/index.html's recorded runs, policies and chart. A list of lines becomes text."""
    data = json.loads(re.search(r'id="page-data">(.*?)</script>', read(root, "docs/index.html"), flags=re.S).group(1))

    def text(v):
        if isinstance(v, dict):
            return {k: "\n".join(x) if k in ("src", "out", "rule", "code", "c") else text(x) for k, x in v.items()}
        return [text(x) for x in v] if isinstance(v, list) else v
    return text(data)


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
    front = read(root, "docs/index.html")
    modules = len(re.findall(r"^## Module: ", read(root, "docs/API_REFERENCE.md"), flags=re.M))
    for said, true, what in ((r"\b(\d+) polyglot languages", sum(not l["governance_only"] for l in gov), "languages NAAb runs"),
                             (r"\b(\d+)(?:-module standard library| standard library modules)", modules, "modules")):
        counts = re.findall(said, front)
        checked += 1
        if not counts or {int(c) for c in counts} != {true}:
            problems.append(f"the front page counts {counts} {what}, and there are {true}")
    release = read(root, ".github/workflows/release.yml")
    for name in sorted(set(re.findall(r"naab-(?:linux|macos|windows)-\w+\.(?:tar\.gz|zip)", front))):
        checked += 1
        if name not in release:
            problems.append(f"the front page downloads {name}, which release.yml does not build")


def page_look(root):
    """The builder has the front page's colours, and the same links in its header and footer."""
    global checked
    front, builder = read(root, "docs/index.html"), read(root, "docs/governance.html")
    for what, block in (("light colours", r"^:root \{.*?^\}"), ("dark colours", r'^html\[data-theme="dark"\] \{.*?^\}')):
        a, b = (re.search(block, page, flags=re.S | re.M) for page in (front, builder))
        checked += 1
        if not a or not b or a[0] != b[0]:
            problems.append(f"docs/governance.html's {what} are not docs/index.html's")
    for part in ("header", "footer"):
        # On the builder the front page's own sections are index.html#..., and its menu names itself first.
        a, b = (re.findall(r'<a [^>]*?href="([^"]+)"', re.search(f"<{part}.*?</{part}>", page, flags=re.S)[0]) for page in (front, builder))
        b = [re.sub(r"^index\.html", "", h) or "#top" for h in b if h != "governance.html"]
        checked += len(a)
        if a != b:
            problems.append(f"the {part}s link to different places: {sorted(set(a) ^ set(b)) or 'the order differs'}")


def page_json(page, out):
    global checked
    shown = [html.unescape(re.sub(r"<[^>]+>", "", b)).strip()
             for b in re.findall(r"<pre[^>]*>(.*?)</pre>", read(page), flags=re.S)]
    if 'id="page-data"' in read(page):
        data = page_data(os.path.join(os.path.dirname(page), ".."))
        shown += [p["code"] for p in data["policies"].values()] + [s["rule"] for s in data["scenes"]]
        shown += [f["c"] for f in data["files"] if "c" in f] + [data["koban"]["rule"]]
    for text in shown:
        if text.startswith('"'):     # one section of a policy
            text = '{"version": "5.0", "mode": "enforce",\n' + text + "}"
        if text.startswith("{"):
            with open(os.path.join(out, f"{checked}.json"), "w", encoding="utf-8") as f:
                f.write(text)
            checked += 1


def page_map(root):
    """l: the baseline. w: the October run without Landlock, which docs/protection-map.md says
    differs only where a cell was open and is contained now."""
    global checked
    code = {"CONTAINED": "c", "TEXT-ONLY": "t", "OPEN": "o", "NO_API": "n"}
    base = json.loads(read(root, "tools/protmap/baseline.json"))["root"]
    levels = [f"{lv}/{sh}" for sh in ("deny", "shell") for lv in ("restricted", "standard", "elevated", "unrestricted")]
    seen, without = 0, ""
    for row in page_data(root)["map"]:
        lang = {"C++": "cpp"}.get(row["name"], row["name"].lower())
        for i, action in enumerate(("exec", "read", "write", "net", "env")):
            keys = [f"{lang}/{action}/{lv}" for lv in levels]
            true = "".join(code[base[k]] for k in keys if k in base)
            seen, checked, without = seen + len(true), checked + 1, without + row["w"][i]
            if row["l"][i] != true:
                problems.append(f"the chart shows {lang}/{action} as {row['l'][i]}, and the baseline says {true}")
            if len(row["w"][i]) != len(true) or any(w != t and (w, t) != ("o", "c") for w, t in zip(row["w"][i], true)):
                problems.append(f"the chart without Landlock shows {lang}/{action} as {row['w'][i]}, against {true} with it")
    counts = "contained, {n} no-api, {t} **text-only**, {o} **open**".format(**{k: without.count(k) for k in "nto"})
    if f"{without.count('c')} {counts}" not in " ".join(read(root, "docs/protection-map.md").split()):
        problems.append(f"docs/protection-map.md does not count {without.count('c')} {counts} without Landlock")
    if seen != len(base):
        problems.append(f"the chart shows {seen} cells of {len(base)}")


def page_runs(root, binary):
    """Runs what the front page shows, under the policy the page shows."""
    global checked
    data, page = page_data(root), read(root, "docs/index.html")
    policy = data["policies"]["full"]["code"]
    scenes = {s["id"]: s for s in data["scenes"]}

    def element(name):
        return html.unescape(re.sub(r"<[^>]+>", "", re.search(rf'<(\w+)[^>]* id="{name}"[^>]*>(.*?)</\1>', page, flags=re.S).group(2)))

    def same(text):
        return " ".join(text.split())

    with tempfile.TemporaryDirectory(prefix="naab_page_") as top:
        top = os.path.realpath(top)
        env = dict(os.environ, HOME=top, API_SECRET_KEY="demo-secret", USER_QUERY="x; ls", GEMINI_API_KEY="placeholder",
                   PATH=os.path.dirname(os.path.abspath(binary)) + os.pathsep + os.environ["PATH"])

        def go(command, cwd):
            r = subprocess.run(command, cwd=cwd, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
            return r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")

        def program(name, source):
            d = os.path.join(top, name)
            os.mkdir(d)
            for f, text in (("govern.json", policy), (name + ".naab", source + "\n")):
                with open(os.path.join(d, f), "w", encoding="utf-8") as h:
                    h.write(text)
            rc, out, err = go([os.path.abspath(binary), name + ".naab"], d)
            if read(d, "govern.json") != policy:
                problems.append(f"{name}: govern.json was changed")
            return rc, out.strip(), (out + err).replace(d, "/home/you/project")

        for s in scenes.values():
            checked += 1
            rc, out, both = program(s["id"], s["src"])
            if rc != s["rc"]:
                problems.append(f"{s['id']}: the page shows exit {s['rc']}, and it exits {rc}")
            if not s["rc"]:
                if out != s["out"]:
                    problems.append(f"{s['id']}: it prints {out!r}")
                continue
            shown = s["out"].rstrip()
            cut = shown.endswith("\n  ...")
            shown = shown[:-len("\n  ...")] if cut else shown
            _, found, rest = both.partition(shown)
            rest = re.split(r"^(?:\[|-- )", rest, maxsplit=1, flags=re.M)[0].strip()     # status lines follow
            if not found:
                lost = [x for x in shown.split("\n") if x not in both]
                problems.append(f"{s['id']}: the refusal differs at {lost[:2] or 'the order of its lines'}")
            elif bool(rest) != cut:
                problems.append(f"{s['id']}: the page " + ("marks a cut where the output ends" if cut else f"does not mark the cut before {rest[:80]!r}"))
        checked += 1
        if same(element("refusal")) != same(scenes["leak"]["out"]):
            problems.append("the refusal taken apart is not the leak demo's")
        for name, s in data["samples"].items():
            s = dict(scenes.get(s.get("scene"), {}), **s)
            checked += 1
            rc, out, _ = program("sample_" + name, s.get("code", s.get("src")))
            if rc or out != s["out"]:
                problems.append(f"sample {name}: it exits {rc} and prints {out!r}")

        # the koban: made from the page's program and rules, looked into, then started where its file is
        checked += 2
        k, d = data["koban"], os.path.join(top, "koban")
        os.mkdir(d)
        for f, text in ((k["name"] + ".naab", k["src"] + "\n"), ("govern.json", k["rule"]), ("notes.txt", k["notes"])):
            with open(os.path.join(d, f), "w", encoding="utf-8") as h:
                h.write(text)
        rc, out, err = go([os.path.abspath(binary), "build", k["name"] + ".naab"], d)
        if rc:
            problems.append(f"koban: build exits {rc}: {same(err)[-160:]}")
        else:
            for name, want in (("kobanInspect", 0), ("kobanRun", k["rc"])):
                shown = element(name)
                said, exits = "", []
                for command in re.findall(r"^\$ (.*)$", shown, flags=re.M):
                    rc, out, _ = go(["bash", "-c", "exec 2>&1; " + command], d)     # one stream, as a terminal shows it
                    said, exits = said + "$ " + command + "\n" + out, exits + [rc]
                if exits[:1] != [want] or any(exits[1:]):
                    problems.append(f"koban: {name}'s commands exit {exits}, and the page shows {want}")
                at = 0
                for part in re.split(r"^\.\.\.$\n?", shown, flags=re.M):     # "..." marks what the page leaves out
                    i = said.find(part.strip("\n"), at)
                    if i < 0:
                        problems.append(f"koban: {name} differs at {part.strip()[:80]!r}")
                        break
                    at = i + len(part.strip("\n"))
            checked += 1
            if element("kobanRun").strip() not in read(root, "README.md"):
                problems.append("koban: README.md does not show the front page's run")
            if read(d, "notes.txt") != k["notes"]:
                problems.append("koban: notes.txt was changed")

        # what a visitor copies: the first command, then the install steps
        checked += 2
        first = os.path.join(top, "first")
        os.mkdir(first)
        rc, out, err = go(["bash", "-c", element("quickInit")], first)
        if rc:
            problems.append(f"the first command, {element('quickInit')!r}, exits {rc}: {same(err + out)[-160:]}")
        steps = os.path.join(top, "steps")
        os.mkdir(steps)
        rc, out, err = go(["bash", "-ec", element("init")], steps)
        made = sorted(os.listdir(os.path.join(steps, "hello"))) if os.path.isdir(os.path.join(steps, "hello")) else []
        if rc or made != [".gitignore", "govern.json", "naab.toml"]:
            problems.append(f"the install step exits {rc} and makes {made}")
        else:
            with open(os.path.join(steps, "hello", "hello.naab"), "w", encoding="utf-8") as h:
                h.write(element("hello") + "\n")
            rc, out, err = go([os.path.abspath(binary), "hello.naab"], os.path.join(steps, "hello"))
            if rc or f'stdout</span>{html.escape(out.strip())}</pre>' not in page:
                problems.append(f"hello.naab exits {rc} and prints {out.strip()!r}")


if __name__ == "__main__":
    command, args = sys.argv[1], sys.argv[2:]
    if command == "links":
        links(args)
    else:
        {"api": api, "scores": scores, "page-table": page_table, "page-lists": page_lists, "page-json": page_json, "page-look": page_look,
         "page-map": page_map, "page-runs": page_runs}[command](*args)
    for p in problems:
        print("  " + p)
    print("checked", checked)
    sys.exit(1 if problems or not checked else 0)
