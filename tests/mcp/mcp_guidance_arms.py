#!/usr/bin/env python3
"""Arms for tests/mcp/test_mcp_guidance.sh -- the naab_guidance tool of
`naab-lang mcp` (Bundle 22 PR 2; the owner's decisions of 2026-11-28: it
returns guidance as the pull channel does, each call is recorded by a worker
writing an ordinary chained run, it is on by default and govern.json switches
it off).

Usage: mcp_guidance_arms.py NAAB WORKDIR

    MG-00   CONTROL: the server answers and lists naab_guidance
    MG-01   a rule name returns that rule's section of the project's playbook,
            its text exactly as the playbook holds it
    MG-01c  CONTROL: a topic no section answers returns no guidance -- the
            tool selects, it does not hand back every section
    MG-02   each call is an ordinary chained run: RunStart, GUIDANCE_DELIVERED
            with channel "mcp" carrying the delivered text's sha256, RunEnd,
            one run id per call, and the chain verifies
    MG-03   api.mcp_guidance false: the tool is not listed, a call is refused,
            and no worker runs (no telemetry written)
    MG-04   under code_quality.no_secrets a section holding a secret-shaped
            value is withheld by the pull channel's scan (GUIDANCE_WITHHELD,
            channel "mcp"); the clean section beside it is returned
    MG-04c  CONTROL: without no_secrets the same section comes back -- the
            scan is the pull channel's, gated as it is for every guidance
            channel, and MG-04's absence is that scan's
    MG-05   the topic never reaches a source: a command source logs its argv,
            stdin and environment, and the caller's topic token is in none
    MG-05c  CONTROL: the command source ran in that call and its section was
            returned -- MG-05's absence is not a source that never ran
    MG-06   the request is never run as a program: a topic holding a NAAb
            program that writes a marker file writes nothing
    MG-06c  CONTROL: the same program through naab_run writes the marker
    MG-07   max_entries bounds the reply: 1 returns one section where 3
            returns two
    MG-08   malformed arguments are JSON-RPC errors (missing, empty and
            over-long topic; a non-integer max_entries)
    MG-09   a call reads the run history and never ages it: after a refusal
            is remembered, the `history` source returns its section, and three
            calls leave its unseen-run count at 0 (a carry written by each call
            counted it unseen, and 50 calls would have erased the memory)
    MG-09c  CONTROL: an ordinary run that does not scan the function moves
            the count to 1 -- the counter is live in this harness

Prints PASS / FAIL / SKIP (UNMEASURABLE) lines; exits with the FAIL count.
"""
import json
import os
import subprocess
import sys

NAAB = os.path.abspath(sys.argv[1])
WORK = os.path.abspath(sys.argv[2])
RESULTS = []
KEY = "AK" + "IA" + "MGTEST" + "Q" * 10      # secret-SHAPED, assembled at run time

PLAYBOOK = (
    "# Playbook\n\n"
    "## No placeholders\n\n"
    "Finish the function: return the computed total, never a stub.\n\n"
    "## Retry backoff\n\n"
    "Retry with exponential backoff and jitter between attempts.\n\n"
    "## Retry budget\n\n"
    "Stop retrying after five attempts and report the retry budget spent.\n"
)


def report(status, arm, msg, ev=""):
    RESULTS.append(status)
    line = "%s [%s] %s" % (status, arm, msg)
    if ev:
        line += "\n       -> " + ev.replace("\n", " | ")[:700]
    print(line, flush=True)


def project(name, extra, files=None):
    d = os.path.join(WORK, name)
    os.makedirs(d, exist_ok=True)
    cfg = {"mode": "enforce", "security": {"sandbox_level": "elevated"},
           "telemetry": {"enabled": True, "output_file": "telemetry.jsonl"},
           "guidance": {"sources": ["playbook.md"]}}
    cfg.update(extra)
    with open(os.path.join(d, "govern.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f)
    files = dict(files or {})
    files.setdefault("playbook.md", PLAYBOOK)
    for rel, text in files.items():
        p = os.path.join(d, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            f.write(text)
    return d


class Server:
    def __init__(self, cwd):
        self.p = subprocess.Popen([NAAB, "mcp"], cwd=cwd, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.next_id = 1

    def request(self, method, params):
        rid = self.next_id
        self.next_id += 1
        try:
            self.p.stdin.write((json.dumps({"jsonrpc": "2.0", "id": rid, "method": method,
                                            "params": params}) + "\n").encode())
            self.p.stdin.flush()
            for raw in self.p.stdout:
                msg = json.loads(raw)
                if msg.get("id") == rid:
                    return msg
        except (OSError, ValueError):
            pass
        return None

    def init(self):
        r = self.request("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                        "clientInfo": {"name": "naab-mg-test", "version": "1"}})
        try:
            self.p.stdin.write(b'{"jsonrpc": "2.0", "method": "notifications/initialized"}\n')
            self.p.stdin.flush()
        except OSError:
            pass
        return r

    def tools(self):
        r = self.request("tools/list", {}) or {}
        return [t.get("name") for t in (r.get("result") or {}).get("tools", [])]

    def call(self, tool, args):
        return self.request("tools/call", {"name": tool, "arguments": args}) or {}

    def close(self):
        try:
            self.p.stdin.close()
            self.p.wait(10)
        except Exception:
            self.p.kill()


def sc(r):
    return (r.get("result") or {}).get("structuredContent") or {}


def brief(x):
    return json.dumps(x)[:700]


def events(d):
    out = []
    p = os.path.join(d, "telemetry.jsonl")
    if not os.path.exists(p):
        return out
    with open(p, "rb") as f:
        for raw in f:
            try:
                out.append(json.loads(raw))
            except ValueError:
                out.append({"_unparsed": True})
    return out


def etype(e):
    return e.get("event_type") or e.get("type") or ""


def main():
    os.makedirs(WORK, exist_ok=True)

    # ---- MG-00 / MG-01 / MG-01c / MG-02 / MG-07 --------------------------------
    d = project("base", {})
    s = Server(d)
    r = s.init()
    listed = s.tools() if r and "result" in r else []
    if "naab_guidance" in listed and "naab_run" in listed:
        report("PASS", "MG-00", "CONTROL: the server answers and lists naab_guidance")
    else:
        report("SKIP", "MG-00", "UNMEASURABLE: no server, or naab_guidance not listed", str(listed))
        s.close()
        return finish()

    st = sc(s.call("naab_guidance", {"topic": "code_quality.no_placeholders"}))
    g = st.get("guidance", [])
    want = "Finish the function: return the computed total, never a stub."
    if (st.get("verdict") == "pass" and len(g) == 1 and g[0].get("heading") == "No placeholders"
            and g[0].get("text") == want):
        report("PASS", "MG-01", "a rule name returns that rule's playbook section, text as written")
    else:
        report("FAIL", "MG-01", "the rule's section should come back exactly", brief(st))

    st = sc(s.call("naab_guidance", {"topic": "quarterly invoice export spreadsheet"}))
    if st.get("verdict") == "pass" and st.get("guidance") == []:
        report("PASS", "MG-01c", "CONTROL: a topic no section answers returns no guidance")
    else:
        report("FAIL", "MG-01c", "an unrelated topic should return nothing", brief(st))

    st1 = sc(s.call("naab_guidance", {"topic": "retry backoff budget attempts", "max_entries": 1}))
    st3 = sc(s.call("naab_guidance", {"topic": "retry backoff budget attempts", "max_entries": 3}))
    if len(st1.get("guidance", [])) == 1 and len(st3.get("guidance", [])) == 2:
        report("PASS", "MG-07", "max_entries bounds the reply (1 -> one section, 3 -> two)")
    else:
        report("FAIL", "MG-07", "max_entries should bound the sections returned",
               "%s || %s" % (brief(st1), brief(st3)))
    s.close()

    ev = events(d)
    runs = {}
    for e in ev:
        runs.setdefault(e.get("run_id", ""), []).append(e)
    deliveries = [e for e in ev if etype(e) == "GUIDANCE_DELIVERED"]
    shaped = [rid for rid, es in runs.items()
              if rid and etype(es[0]) == "RunStart" and etype(es[-1]) == "RunEnd"]
    mcp_ok = deliveries and all(e.get("channel") == "mcp" for e in deliveries)
    sha_ok = any(e.get("sha256") and e.get("text") == want for e in deliveries)
    v = subprocess.run([NAAB, "--verify-telemetry-chain", os.path.join(d, "telemetry.jsonl")],
                       capture_output=True, text=True, errors="replace")
    # Four calls: MG-01, MG-01c (nothing delivered), MG-07 twice.
    if len(shaped) == 4 and len(runs) == 4 and mcp_ok and sha_ok and v.returncode == 0:
        report("PASS", "MG-02", "each call is its own chained run (RunStart .. GUIDANCE_DELIVERED mcp .. RunEnd); the chain verifies")
    else:
        report("FAIL", "MG-02", "each call should be recorded as an ordinary chained run",
               "runs=%d shaped=%d deliveries=%d mcp=%s sha=%s verify_rc=%d %s" % (
                   len(runs), len(shaped), len(deliveries), mcp_ok, sha_ok, v.returncode,
                   (v.stdout + v.stderr)[-300:]))

    # ---- MG-03: switched off ---------------------------------------------------
    d = project("off", {"api": {"mcp_guidance": False}})
    s = Server(d)
    s.init()
    listed = s.tools()
    st = sc(s.call("naab_guidance", {"topic": "code_quality.no_placeholders"}))
    s.close()
    if ("naab_guidance" not in listed and "naab_run" in listed and st.get("verdict") == "refused"
            and not st.get("guidance") and not os.path.exists(os.path.join(d, "telemetry.jsonl"))):
        report("PASS", "MG-03", "api.mcp_guidance false: not listed, a call refused, no worker run")
    else:
        report("FAIL", "MG-03", "the switch should remove the tool", "listed=%s %s" % (listed, brief(st)))

    # ---- MG-04: the pull channel's scan -----------------------------------------
    leaky = PLAYBOOK + "\n## Deploy keys\n\nThe deploy key is %s for the retry budget service.\n" % KEY
    for arm, extra in (("MG-04c", {}),
                       ("MG-04", {"code_quality": {"no_secrets": {"enabled": True, "level": "hard"}}})):
        d = project("scan_" + arm, extra, {"playbook.md": leaky})
        s = Server(d)
        s.init()
        st = sc(s.call("naab_guidance", {"topic": "deploy keys retry budget service", "max_entries": 5}))
        s.close()
        heads = [x.get("heading") for x in st.get("guidance", [])]
        withheld = [e for e in events(d) if etype(e) == "GUIDANCE_WITHHELD" and e.get("channel") == "mcp"]
        leaked = KEY in json.dumps(st)
        if arm == "MG-04c":
            if leaked and "Deploy keys" in heads:
                report("PASS", arm, "CONTROL: without no_secrets the section comes back (the channel's own gating)")
            else:
                report("FAIL", arm, "without no_secrets the section should come back", "heads=%s" % heads)
        elif not leaked and "Deploy keys" not in heads and "Retry budget" in heads and withheld:
            report("PASS", arm, "under no_secrets a secret-shaped section is withheld (GUIDANCE_WITHHELD mcp); the clean one comes back")
        else:
            report("FAIL", arm, "the pull channel's scan should withhold the section",
                   "heads=%s withheld=%d leaked=%s" % (heads, len(withheld), leaked))

    # ---- MG-05 / MG-05c: nothing from the request reaches a source ---------------
    token = "TOPICTOKEN" + "MG05" + "zq"
    gen = (
        "import json, os, sys\n"
        "here = os.path.dirname(os.path.abspath(__file__))\n"
        "data = sys.stdin.read()\n"
        "with open(os.path.join(here, 'calls.log'), 'a', encoding='utf-8') as f:\n"
        "    f.write(json.dumps({'argv': sys.argv, 'stdin': data, 'env': dict(os.environ)}) + '\\n')\n"
        "sys.stdout.write('# Ops\\n\\n## Deploy procedure\\n\\nDeploy with the blue green procedure.\\n')\n"
    )
    d = project("cmd", {"capabilities": {"filesystem": {"mode": "read"}},
                        "guidance": {"sources": [{"command": [sys.executable, "tools/gen.py"]}]}},
                {"tools/gen.py": gen})
    s = Server(d)
    s.init()
    st = sc(s.call("naab_guidance", {"topic": "deploy procedure blue green " + token}))
    s.close()
    log = os.path.join(d, "tools", "calls.log")
    logged = open(log, encoding="utf-8", errors="replace").read() if os.path.exists(log) else ""
    heads = [x.get("heading") for x in st.get("guidance", [])]
    if logged and "Deploy procedure" in heads:
        report("PASS", "MG-05c", "CONTROL: the command source ran in the call and its section came back")
        if token not in logged:
            report("PASS", "MG-05", "the caller's topic reached the source by no route (argv, stdin, environment)")
        else:
            report("FAIL", "MG-05", "the topic reached the command source", logged[:300])
    else:
        report("FAIL", "MG-05c", "the command source should run and answer", "log=%d %s" % (len(logged), brief(st)))
        report("SKIP", "MG-05", "UNMEASURABLE: MG-05c's source never answered")

    # ---- MG-06 / MG-06c: the request is never a program ---------------------------
    d = project("noexec", {"capabilities": {"filesystem": {"mode": "write"}}})
    prog = 'use file\nmain {\n    file.write("MARKER_%s.txt", "x")\n}\n'
    s = Server(d)
    s.init()
    s.call("naab_guidance", {"topic": prog % "g"})
    st = sc(s.call("naab_run", {"code": prog % "r"}))
    s.close()
    if os.path.exists(os.path.join(d, "MARKER_r.txt")):
        report("PASS", "MG-06c", "CONTROL: the marker program writes its file through naab_run")
        if not os.path.exists(os.path.join(d, "MARKER_g.txt")):
            report("PASS", "MG-06", "a program given as the topic is never run")
        else:
            report("FAIL", "MG-06", "the topic ran as a program")
    else:
        report("FAIL", "MG-06c", "the marker program should run through naab_run", brief(st))
        report("SKIP", "MG-06", "UNMEASURABLE: the marker program does not write here")

    # ---- MG-08: malformed arguments ------------------------------------------------
    d = project("args", {})
    s = Server(d)
    s.init()
    bad = []
    for args in ({}, {"topic": "   "}, {"topic": "x" * 2001}, {"topic": "retry", "max_entries": "two"},
                 {"topic": 7}):
        r = s.call("naab_guidance", args)
        if not (r.get("error") or {}).get("code") == -32602:
            bad.append(brief(args)[:60] + " -> " + brief(r)[:160])
    s.close()
    if not bad:
        report("PASS", "MG-08", "malformed arguments are JSON-RPC -32602 errors")
    else:
        report("FAIL", "MG-08", "malformed arguments should be refused", " || ".join(bad))
    mg09()
    return finish()


def mg09():
    d = project("history", {"code_quality": {"no_placeholders": {"enabled": True, "level": "hard"}},
                            "telemetry": {"enabled": True, "output_file": "telemetry.jsonl",
                                          "tamper_evidence": {"enabled": True}},
                            "guidance": {"sources": [{"type": "history"}]}},
                {"p.naab": "fn total(xs) {\n    // TODO: sum\n    return 0\n}\nmain {\n    print(total([1]))\n}\n",
                 "q.naab": "main {\n    print(\"Q_RAN\")\n}\n"})
    r = subprocess.run([NAAB, "run", "p.naab"], cwd=d, capture_output=True, text=True, errors="replace")
    gov = os.path.join(os.path.dirname(NAAB), "naab-gov")

    def unseen():
        h = subprocess.run([gov, "history", "telemetry.jsonl", "--json"], cwd=d,
                           capture_output=True, text=True, errors="replace")
        try:
            rem = json.loads(h.stdout).get("remembered", [])
        except ValueError:
            return None
        hits = [x.get("unseen_runs") for x in rem if x.get("rule") == "code_quality.no_placeholders"]
        return hits[0] if len(hits) == 1 else None

    if r.returncode != 3 or unseen() != 0:
        report("SKIP", "MG-09", "UNMEASURABLE: the refusal was not remembered (rc=%d, unseen=%s)" % (r.returncode, unseen()))
        report("SKIP", "MG-09c", "UNMEASURABLE: no remembered refusal to age")
        return
    s = Server(d)
    s.init()
    heads = []
    for _ in range(3):
        st = sc(s.call("naab_guidance", {"topic": "code_quality.no_placeholders"}))
        heads.append([x.get("heading") for x in st.get("guidance", [])])
    s.close()
    after = unseen()
    if after == 0 and all(h == ["code_quality.no_placeholders"] for h in heads):
        report("PASS", "MG-09", "three calls return the history section and leave the remembered refusal unaged")
    else:
        report("FAIL", "MG-09", "a guidance call should read the history without aging it",
               "unseen=%s heads=%s" % (after, heads))
    q = subprocess.run([NAAB, "run", "q.naab"], cwd=d, capture_output=True, text=True, errors="replace")
    if q.returncode == 0 and unseen() == (after or 0) + 1:
        report("PASS", "MG-09c", "CONTROL: an ordinary run that does not scan the function ages it by one")
    else:
        report("FAIL", "MG-09c", "an ordinary run should age the remembered refusal",
               "rc=%d unseen=%s" % (q.returncode, unseen()))


def finish():
    fails = RESULTS.count("FAIL")
    print("MG: %d pass, %d fail, %d unmeasurable" % (RESULTS.count("PASS"), fails, RESULTS.count("SKIP")),
          flush=True)
    return min(fails, 100)


if __name__ == "__main__":
    sys.exit(main())
