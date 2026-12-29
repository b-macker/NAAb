#!/usr/bin/env python3
"""Runs programs as a folder and as an app made from it, and compares them.

    app_parity.py NAAB REPO WORKDIR PROGRAM...

For each program (a path in REPO) the project that holds it -- the folder of
its govern.json -- is copied for each side. Every agent is pointed at a stand-in
model (tests/helpers/agent_stub.py), one for each side with the same answers, so
an agent program runs instead of stopping for want of a key. One copy is run with
`naab-lang run`; the app is built from another and started in a fresh one.

One line per program:

    SAME     exit=E requests=N lines=L uncompared=U PROGRAM
    DIFFER   what differs: PROGRAM
    REFUSED  why, in build's words: PROGRAM

"Same" is the exit status, what the program printed, and the requests the model
got, byte for byte but for times and pytest's random names. What NAAb says itself
is left out: it goes to stdout for a folder and to stderr for an app. The folder
is run twice: a line or request its two runs do not agree on cannot be compared,
and U counts those, so nothing is passed over without a word.
"""
import collections
import concurrent.futures
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time

NAAB, REPO, WORK = sys.argv[1:4]
WORK = os.path.realpath(WORK)   # as programs name it: a Mac's folder for temporary files is a link
STUB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "agent_stub.py")
VARIABLES = ["GEMINI_API_KEY", "ANTHROPIC_API_KEY", "GK1", "GK2", "GK3", "GK4", "GK5"]


def project_of(program):
    folder = os.path.dirname(os.path.join(REPO, program))
    while not os.path.exists(os.path.join(folder, "govern.json")):
        folder = os.path.dirname(folder)
    return folder


def point_at(folder, port):
    path = os.path.join(folder, "govern.json")
    with open(path, encoding="utf-8") as f:
        rules = json.load(f)
    for agent in (rules.get("agents") or {}).values():
        if isinstance(agent, dict):
            agent["api_base"] = "http://127.0.0.1:%d" % port
            for name in ([agent["api_key_env"]] if isinstance(agent.get("api_key_env"), str)
                         else agent.get("api_key_env") or []):
                os.environ[name] = "stub-key"
    with open(path, "w", encoding="utf-8") as f:
        json.dump(rules, f)
    if os.path.exists(path + ".sig"):
        os.remove(path + ".sig")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def one_side(work, program, name, port, app):
    """Run one side in work/<name>; returns (exit status, program output, requests)."""
    top = os.path.join(work, name)
    here, state, home = (os.path.join(top, d) for d in ("project", "stub", "home"))
    shutil.copytree(project_of(program), here, symlinks=True)
    os.makedirs(state)
    os.makedirs(home)
    point_at(here, port)
    inner = os.path.relpath(os.path.join(REPO, program), project_of(program))
    env = dict(os.environ, HOME=home, NAAB_TRUST_STORE_DIR=os.path.join(top, "no-keys"))
    for v in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"):
        env.pop(v, None)
    if app:
        made = os.path.join(top, "made")
        # From a copy of its own: build runs the project's check, which adds to
        # the project's run record, and some of these programs read theirs.
        source = os.path.join(top, "source")
        shutil.copytree(project_of(program), source, symlinks=True)
        point_at(source, port)
        built = subprocess.run([NAAB, "build", inner, "-o", made], cwd=source, env=env,
                               stdin=subprocess.DEVNULL, capture_output=True)
        shutil.rmtree(source)
        if built.returncode != 0:
            said = built.stderr.decode("utf-8", "replace").split("naab-lang build: ")[-1].splitlines()
            return "REFUSED  %s" % " ".join(l.strip() for l in said[:1] + [l for l in said if l.startswith("  - ")])
        command = [made]
    else:
        command = [NAAB, "run", "--", inner]
    fixture = os.path.join(top, "answers.json")
    with open(fixture, "w", encoding="utf-8") as f:
        json.dump({"responses": [{"content": '{"answer": "stub", "steps": ["one"]}',
                                  "input_tokens": 9, "output_tokens": 9}]}, f)
    stub = subprocess.Popen([sys.executable, STUB, str(port), fixture, state],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        try:
            ran = subprocess.run(command, cwd=here, env=env, stdin=subprocess.DEVNULL,
                                 capture_output=True, timeout=90)
        except subprocess.TimeoutExpired:
            return "timeout"
    finally:
        stub.terminate()
        stub.wait()
    requests = []
    for n in sorted((f for f in os.listdir(state) if re.fullmatch(r"req_\d+\.json", f)), key=lambda f: int(f[4:-5])):
        with open(os.path.join(state, n), encoding="utf-8", errors="replace") as f:
            requests.append(f.read())
    out = ran.stdout.decode("utf-8", "replace")
    if not app:   # "Error: ..." and what follows it is NAAb's, printed last
        out = re.split(r"(?m)^(?:Error|Governance error): ", out)[0]
    return ran.returncode, out, requests


def paths_away(text, top):
    """This side's own folders, by what they are, and how long things took."""
    for a, b in ((os.path.join(top, "made"), "PROJECT"), (os.path.join(top, "project"), "PROJECT"), (top, "TOP")):
        text = text.replace(a, b)
    text = re.sub(r"pytest-cache-files-\w+", "pytest-cache-files", text)   # a random name
    return re.sub(r"\b\d+(\.\d+)?(ms|s)\b", r"N\2", text)


def compare(program):
    work = os.path.join(WORK, re.sub(r"[^A-Za-z0-9]+", "_", program))
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    sides = {}
    port = free_port()   # one port, used in turn: it is in the rules both sides hold
    for name, app in (("folder", False), ("app", True), ("folder2", False)):
        top = os.path.join(work, name)
        got = one_side(work, program, name, port, app)
        # Gone as soon as it is read: a copy of the examples for each side of
        # each program filled a disk.
        shutil.rmtree(top, ignore_errors=True)
        if isinstance(got, str):
            return "%s: %s" % (got, program)
        sides[name] = (got[0], paths_away(got[1], top), [paths_away(r, top) for r in got[2]])
    a, b, again = sides["folder"], sides["app"], sides["folder2"]
    if a[0] != b[0]:
        return "DIFFER   exit %s as a folder, %s as an app: %s" % (a[0], b[0], program)

    if len(a[1].splitlines()) != len(b[1].splitlines()):
        return "DIFFER   it printed %d lines as a folder, %d as an app: %s" % (
            len(a[1].splitlines()), len(b[1].splitlines()), program)
    # What two folder runs do not agree on cannot be compared, and is counted.
    unsteady = 0
    for l, m, n in zip(a[1].splitlines(), b[1].splitlines(), again[1].splitlines()):
        unsteady += l != n
        if l == n and l != m:
            return "DIFFER   printed %r as a folder, %r as an app: %s" % (l[:80], m[:80], program)
    if len(a[2]) != len(b[2]):
        return "DIFFER   %d requests as a folder, %d as an app: %s" % (len(a[2]), len(b[2]), program)
    # Calls made side by side arrive in any order.
    folder, app = collections.Counter(a[2]), collections.Counter(b[2])
    steady = folder & collections.Counter(again[2])
    if steady - app:
        return "DIFFER   %d of %d requests the model got: %s" % (
            sum((steady - app).values()), len(a[2]), program)
    return "SAME     exit=%s requests=%d lines=%d uncompared=%d %s" % (
        a[0], len(a[2]), len(a[1].splitlines()), unsteady + sum((folder - steady).values()), program)


with concurrent.futures.ThreadPoolExecutor(4) as pool:
    for v in VARIABLES:
        os.environ[v] = "stub-key"
    for line in pool.map(compare, sys.argv[4:]):
        print(line, flush=True)
