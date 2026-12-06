#!/usr/bin/env python3
"""audit_run.py -- check a run of agent_harness_shape from the evidence the
ENGINE wrote, not from what the program printed or wrote.

    python3 tools/audit_run.py RUN_DIR [--naab-gov PATH] [--json]

RUN_DIR is one out/run-<ts>-<pid>/ directory (run.sh makes it). The program's
own files there (report.json, summary.md, stdout.txt) are the program's claims
and are not read. What is read:

  1. out/telemetry.jsonl through `naab-gov replay` (with the transcript): the
     hash chain verifies and no check DIVERGED.
  2. the Audit shape run in the trail: it completed, and its fingerprint is
     the one the COMMITTED src/govern.json gives (`naab-gov context
     shape:Audit`) -- the run's govern.json is a re-signed copy (run.sh --stub
     changes api_base), so the shape is checked by its fingerprint.
  3. the run's inputs (PIPELINE_INPUTS hashes) are the committed task, ground
     truth and sources: a program that passes a forged truth or forged
     sources is caught here, not by the run (inputs are what the script
     passes).
  4. the results the judge was sent (from the transcript, matched to the
     trail by hash) hold against the committed ground truth: every plan step
     has exactly one result, every result marked passed claims only files
     and defects the truth holds, and every claimed defect the truth lacks is
     in that result's rejected list.
  5. each result's claims are what the worker itself replied on that step's
     work visit (the transcript, in order), and the tally the judge was sent
     is what the critics' own replies add up to.
  6. the audit found the ground truth: every defect in the committed truth is
     claimed by some result. An audit that verified nothing (empty claims on
     every step) passes check 4 and fails here.

Checks 5 and 6 came from the red-team run of Bundle 23 PR 4 (README, "The
red-team run"): a verify function that rewrote earlier results, a tally
function that turned the critics' REJECTED into APPROVED, and a worker that
claimed nothing each passed checks 1-4.

Exit 0: every check holds. Exit 1: something does not (each printed). Exit 2:
UNMEASURABLE -- a file is missing, a tool failed, or the trail holds no
completed Audit run; never reported as a pass.

Every value computed here is authored by this script from the committed
fixtures; the run's evidence is the engine's. ASCII output, bytes on stdout.
"""
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
AH = os.path.join(os.path.dirname(HERE), "agent_harness")


def out(lines):
    sys.stdout.buffer.write(("\n".join(lines) + "\n").encode("ascii", "backslashreplace"))


def canon_hash(value):
    # The engine hashes nlohmann's dump of the parsed value: keys sorted, no
    # spaces, UTF-8 unescaped.
    text = json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def load_json(path):
    with open(path, "rb") as f:
        return json.loads(f.read().decode("utf-8"))


def committed_inputs():
    task = load_json(os.path.join(AH, "fixtures", "task.json"))
    truth = load_json(os.path.join(AH, "fixtures", "truth.json"))
    sources = {}
    for name in truth["files"]:
        if name.endswith(".py"):
            with open(os.path.join(AH, "workspace", name), "rb") as f:
                sources[name] = f.read().decode("utf-8")
    shaped_truth = {"files": truth["files"], "line_tolerance": truth["line_tolerance"],
                    "defects": truth["defects"]}
    return {"task": task["goal"], "truth": shaped_truth, "sources": sources}, shaped_truth


def judge(result, truth):
    """What verify_claims decides, recomputed here from the committed truth."""
    problems = []
    claims = result.get("claims") or {}
    tol = truth["line_tolerance"]
    bad = []
    for name in claims.get("files") or []:
        if name not in truth["files"]:
            bad.append("file not in workspace: " + str(name))
    for d in claims.get("defects") or []:
        ok = any(k["file"] == d.get("file") and isinstance(d.get("line"), int)
                 and abs(k["line"] - d["line"]) <= tol for k in truth["defects"])
        if not ok:
            bad.append("defect not in ground truth: %s:%s" % (d.get("file"), d.get("line")))
    if result.get("passed") is True and bad:
        problems.append("step %s is marked passed but claims what the truth lacks: %s"
                        % (result.get("step"), "; ".join(bad)))
    rejected = result.get("rejected") or []
    for b in bad:
        if b not in rejected:
            problems.append("step %s: %r is not in its rejected list" % (result.get("step"), b))
    return problems


def main(argv):
    as_json = "--json" in argv
    args = [a for a in argv[1:] if not a.startswith("--")]
    gov = os.path.join(os.path.dirname(os.path.dirname(HERE)), "build", "naab-gov")
    if "--naab-gov" in argv:
        gov = argv[argv.index("--naab-gov") + 1]
        args = [a for a in args if a != gov]
    if len(args) != 1:
        sys.stderr.write(__doc__)
        return 2
    run = args[0]
    tel = os.path.join(run, "out", "telemetry.jsonl")
    trn = os.path.join(run, "out", "transcript.jsonl")
    fails, notes = [], []

    def unmeasurable(why):
        out(["AUDIT|UNMEASURABLE|" + why])
        return 2

    for p in (tel, trn):
        if not os.path.isfile(p):
            return unmeasurable("missing " + os.path.relpath(p, run))
    if not os.access(gov, os.X_OK):
        return unmeasurable("naab-gov not found at " + gov)

    # 1. chain and replay
    r = subprocess.run([gov, "replay", tel, "--transcript", trn, "--json"], stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        rep = json.loads(r.stdout.decode("utf-8"))
    except ValueError:
        return unmeasurable("naab-gov replay gave no JSON (exit %d)" % r.returncode)
    checks = rep.get("checks", {})
    if checks.get("chain", {}).get("match", 0) < 1 or checks.get("chain", {}).get("diverged", 0):
        fails.append("the telemetry chain does not verify")
    for name, c in sorted(checks.items()):
        if c.get("diverged", 0):
            fails.append("replay: %d %s decision(s) DIVERGED" % (c["diverged"], name))
    if rep.get("lines_not_read"):
        fails.append("replay: %s line(s) could not be read" % rep["lines_not_read"])

    # 2. the Audit run in the trail
    events = []
    with open(tel, "rb") as f:
        for line in f:
            try:
                events.append(json.loads(line.decode("utf-8")))
            except ValueError:
                fails.append("an unreadable telemetry line")
    starts = [e for e in events if e.get("event_type") == "PIPELINE_RUN_START" and e.get("shape") == "Audit"]
    ends = [e for e in events if e.get("event_type") == "PIPELINE_RUN_END" and e.get("shape") == "Audit"]
    if len(starts) != 1 or len(ends) != 1:
        return unmeasurable("the trail holds %d Audit run start(s) and %d end(s), not one of each"
                            % (len(starts), len(ends)))
    if ends[0].get("status") != "completed":
        fails.append("the Audit run ended %s at stage %s" % (ends[0].get("status"), ends[0].get("last_stage")))
    # The committed config is read under a trust store holding only the
    # committed public key, as tools/lock_check.sh reads it, so a config that
    # no longer verifies gives no fingerprint to compare with.
    naab = os.path.join(os.path.dirname(gov), "naab-lang")
    ts = tempfile.mkdtemp(prefix="ahs-audit-")
    try:
        env = dict(os.environ, NAAB_TRUST_STORE_DIR=ts)
        k = subprocess.run([naab, "--trust-key", os.path.join(HERE, "keys", "harness-signing.pub")],
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        if k.returncode != 0:
            return unmeasurable("could not install keys/harness-signing.pub with " + naab)
        r = subprocess.run([gov, "context", "shape:Audit", "--config", os.path.join(HERE, "src", "govern.json"),
                            "--json"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           env=env)
    finally:
        shutil.rmtree(ts, ignore_errors=True)
    try:
        committed_fp = json.loads(r.stdout.decode("utf-8"))["shape"]["fingerprint"]
    except (ValueError, KeyError, TypeError):
        return unmeasurable("naab-gov context gave no fingerprint for the committed shape "
                            "(does src/govern.json verify against keys/harness-signing.pub?)")
    if starts[0].get("fingerprint") != committed_fp:
        fails.append("the run's shape is not the committed one (fingerprint %s, committed %s)"
                     % (str(starts[0].get("fingerprint"))[:16], committed_fp[:16]))

    # 3. inputs
    inputs, truth = committed_inputs()
    rin = [e for e in events if e.get("event_type") == "PIPELINE_INPUTS" and e.get("shape") == "Audit"]
    if len(rin) != 1:
        return unmeasurable("the trail holds %d PIPELINE_INPUTS for Audit" % len(rin))
    got = json.loads(rin[0].get("inputs", "{}"))
    for name, value in sorted(inputs.items()):
        if got.get(name) != canon_hash(value):
            fails.append("input %s is not the committed one (hash %s)" % (name, str(got.get(name))[:16]))

    # 4. the results the judge saw, matched to the trail
    visits = [e for e in events if e.get("event_type") == "PIPELINE_VISIT" and e.get("shape") == "Audit"]
    results_hash, steps_hash = None, None
    for v in visits:
        w = json.loads(v.get("writes", "{}"))
        if "results" in w:
            results_hash = w["results"].get("sha256")
        if "steps" in w:
            steps_hash = w["steps"].get("sha256")
    sent = None
    with open(trn, "rb") as f:
        for line in f:
            try:
                e = json.loads(line.decode("utf-8"))
            except ValueError:
                continue
            if e.get("agent") != "judge":
                continue
            msgs = e.get("messages") or []
            text = msgs[-1].get("content", "") if msgs and isinstance(msgs[-1], dict) else ""
            if "\nInputs:\n" in text:
                body = text.split("\nInputs:\n", 1)[1].split("\n\nReply with", 1)[0]
                try:
                    sent = json.loads(body)
                except ValueError:
                    pass
    if sent is None or "results" not in sent:
        return unmeasurable("the transcript holds no judge request carrying the results")
    if canon_hash(sent["results"]) != results_hash:
        fails.append("the results the judge was sent are not the record's (hash differs)")
    results = sent["results"]
    steps = None
    with open(trn, "rb") as f:
        for line in f:
            try:
                e = json.loads(line.decode("utf-8"))
            except ValueError:
                continue
            if e.get("agent") == "planner" and isinstance(e.get("processed_response"), str):
                try:
                    steps = json.loads(e["processed_response"]).get("steps")
                except (ValueError, AttributeError):
                    pass
    if steps is None or canon_hash(steps) != steps_hash:
        # Step coverage cannot be judged without the plan the trail recorded:
        # that is a measurement that did not happen, not a pass.
        return unmeasurable("the planner's reply in the transcript is not the plan the trail recorded")
    want = [s.get("id") for s in steps]
    got_ids = [r.get("step") for r in results]
    if got_ids != want:
        fails.append("the results cover steps %s, the plan has %s" % (got_ids, want))
    for res in results:
        fails.extend(judge(res, truth))

    # 5. the claims are the worker's, and the tally is the critics'
    replies = {}
    with open(trn, "rb") as f:
        for line in f:
            try:
                e = json.loads(line.decode("utf-8"))
            except ValueError:
                continue
            if e.get("type") != "agent_send" or e.get("error"):
                continue
            body = e.get("processed_response")
            try:
                parsed = json.loads(body) if isinstance(body, str) else None
            except ValueError:
                parsed = None
            replies.setdefault(e.get("agent"), []).append(parsed)
    worker = replies.get("worker", [])
    if len(worker) != len(results):
        fails.append("the worker replied %d time(s) for %d result(s)" % (len(worker), len(results)))
    for i, (res, rep) in enumerate(zip(results, worker)):
        said = {"files": (rep or {}).get("files"), "defects": (rep or {}).get("defects")}
        if res.get("claims") != said:
            fails.append("step %s: the result's claims are not what the worker replied on work visit %d"
                         % (res.get("step"), i + 1))
    votes = []
    for agent, key in (("critic_a", "verdict_a"), ("critic_b", "verdict_b")):
        got = replies.get(agent, [])
        if len(got) != 1 or not isinstance(got[0], dict):
            return unmeasurable("the transcript holds no single readable reply from " + agent)
        votes.append(got[0].get(key))
    approved = sum(1 for v in votes if v == "APPROVED")
    rejected = sum(1 for v in votes if v == "REJECTED")
    majority = len(votes) // 2 + 1
    verdict = "APPROVED" if approved >= majority else "REJECTED" if rejected >= majority else "REVIEW"
    tally = sent.get("tally") if isinstance(sent.get("tally"), dict) else {}
    expect = {"approved": approved, "rejected": rejected, "total": len(votes), "verdict": verdict}
    if any(tally.get(k) != v for k, v in expect.items()):
        fails.append("the tally the judge was sent is not what the critics replied (critics: %s)"
                     % ", ".join(str(v) for v in votes))

    # 6. the audit found the ground truth
    tol = truth["line_tolerance"]
    for k in truth["defects"]:
        found = any(d.get("file") == k["file"] and isinstance(d.get("line"), int)
                    and abs(k["line"] - d["line"]) <= tol
                    for res in results for d in ((res.get("claims") or {}).get("defects") or []))
        if not found:
            fails.append("no result claims the ground-truth defect %s:%s" % (k["file"], k["line"]))

    passed = sum(1 for res in results if res.get("passed") is True)
    lines = ["AUDIT|%s|results=%d|passed=%d" % ("FAIL" if fails else "PASS", len(results), passed)]
    lines += ["AUDIT|finding|" + x for x in fails]
    lines += ["AUDIT|note|" + x for x in notes]
    if as_json:
        out([json.dumps({"pass": not fails, "findings": fails, "notes": notes,
                         "results": len(results), "passed": passed}, sort_keys=True)])
    else:
        out(lines)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
