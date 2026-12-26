#!/usr/bin/env python3
"""Runs programs as a folder and as an app made from it, and compares them.

    app_parity.py NAAB REPO WORKDIR PROGRAM...

For each program (a path in REPO) the project that holds it -- the folder of
its govern.json -- is copied twice. Every agent is pointed at a stand-in model
(tests/helpers/agent_stub.py), one for each side with the same answers, so an
agent program runs instead of stopping for want of a key. One copy is run with
`naab-lang run`, the other is built and run as an app started in the same place.

One line per program:

    SAME     exit=E requests=N PROGRAM
    DIFFER   what differs: PROGRAM
    REFUSED  why, in build's words: PROGRAM

"Same" is the exit status, what the program printed, and the requests the model
got, byte for byte. What NAAb says itself is left out: it goes to stdout for a
folder and to stderr for an app. A line both sides change from run to run (a
time, a random number) is found by running the folder a second time.
"""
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
        built = subprocess.run([NAAB, "build", inner, "-o", made], cwd=here, env=env,
                               stdin=subprocess.DEVNULL, capture_output=True)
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

    def steady(one, two):
        """Lines of `one` that a second identical run printed too."""
        return [l for l, m in zip(one.splitlines(), two.splitlines()) if l == m]
    if len(a[1].splitlines()) != len(b[1].splitlines()):
        return "DIFFER   it printed %d lines as a folder, %d as an app: %s" % (
            len(a[1].splitlines()), len(b[1].splitlines()), program)
    for l, m, n in zip(a[1].splitlines(), b[1].splitlines(), again[1].splitlines()):
        if l == n and l != m:
            return "DIFFER   printed %r as a folder, %r as an app: %s" % (l[:80], m[:80], program)
    if len(a[2]) != len(b[2]):
        return "DIFFER   %d requests as a folder, %d as an app: %s" % (len(a[2]), len(b[2]), program)
    if sorted(a[2]) == sorted(again[2]) != sorted(b[2]):   # calls made side by side arrive in any order
        return "DIFFER   a request the model got: %s" % program
    return "SAME     exit=%s requests=%d lines=%d %s" % (a[0], len(a[2]), len(a[1].splitlines()), program)


with concurrent.futures.ThreadPoolExecutor(4) as pool:
    for v in VARIABLES:
        os.environ[v] = "stub-key"
    for line in pool.map(compare, sys.argv[4:]):
        print(line, flush=True)
