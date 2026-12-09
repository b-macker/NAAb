#!/usr/bin/env python3
"""The living-script examples' config operator: a process OUTSIDE the program.

Decision 15 (Bundle 24 PR 3, the owner's decision of 2026-12-03). The
living-script programs used to tune their own govern.json mid-run: read it
with `cat`, write it with `mv` and re-sign it with naab-lang, all through
process.run, holding the signing key's path in their environment. That worked
only because a child process was outside the path policy (CONTRA-013). Under
Linux Landlock a child of the program can no longer touch govern.json, and a
program that can rewrite and re-sign its own governance is the escape the
confinement closes. So the operator moved here: run.sh starts this process
beside the program; the program writes a REQUEST into operator/ with NAAb's
file module and waits; this process decides, rewrites govern.json, signs it
with a key only it holds, and writes the RESULT. The engine's mid-run reload
and ratchet then judge the new file exactly as before.

What it will do is deliberately narrow -- the three requests the examples
make, no general "write this config":
  adjust          the allowlisted field changes the programs' operator agent
                  proposes (the same allowlists and tighten-only rule the
                  in-program function applied; ported, see apply_adjust())
  ratchet_probe   the ENGINE_RATCHET demonstration: loosen three one-way
                  fields at once, so the reload is refused on ratchet grounds
                  (the original values are kept here and returned)
  ratchet_restore put those values back (each a tightening, ratchet-legal)

Usage: config_operator.py WORKDIR --naab NAAB --signing-key KEY [--max-seconds N]

Protocol, files in WORKDIR/operator/ (the program writes the first two):
  request.json   {"id": ID, "kind": KIND, "adjustments": {...}}
  request.ready  ID, written after request.json
  result.json    {"id": ID, "status": STATUS, "log": [lines], "detail": {...}}
  result.ready   ID, written after result.json
STATUS is "" (applied), or no_valid_changes, read_failed, sign_failed,
write_failed, bad_request -- the in-program function's return values, which
the programs already handle.

Standard library only. It stops after --max-seconds (default 7200), when
WORKDIR disappears, or when killed (run.sh's EXIT trap).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time

TIGHTEN_ONLY = ["context_window", "standing_lease_turns"]
ALLOWED_AGENT_FIELDS = ["context_window", "context_strategy", "max_tokens", "standing_lease_turns"]
ALLOWED_CIRCUIT_FIELDS = ["coherence_correction_threshold", "mandate_reinforcement_interval",
                          "coherence_correction_cooldown_turns"]


def apply_adjust(config, adjustments, log):
    """The in-program apply_operator_adjustments(), ported. Returns True when
    something changed. One difference, a fix: the original re-created the
    wrapped circuit_breaker object for every flat circuit field, so only the
    last one survived; here each one is kept."""
    if not isinstance(adjustments, dict):
        log.append("[operator] Adjustments are not an object")
        return False
    known = ALLOWED_AGENT_FIELDS + ALLOWED_CIRCUIT_FIELDS
    # An agent sometimes sends flat adjustments ({"context_strategy": "recent"})
    # instead of agent-wrapped ones; flat fields are the developer's.
    if any(k in known for k in adjustments):
        wrapped = {"developer": {}}
        for k, v in adjustments.items():
            if k in ALLOWED_CIRCUIT_FIELDS:
                wrapped.setdefault("circuit_breaker", {})[k] = v
            elif k in ALLOWED_AGENT_FIELDS:
                wrapped["developer"][k] = v
        adjustments = wrapped
        log.append("[operator] Auto-wrapped flat adjustments as developer fields")
    changed = False
    agents = config.get("agents") or {}
    for name, fields in adjustments.items():
        if not isinstance(fields, dict):
            log.append("[operator] Skipped non-object adjustment for: " + str(name))
            continue
        if name == "circuit_breaker":
            for f, v in fields.items():
                if f in ALLOWED_CIRCUIT_FIELDS:
                    config.setdefault("circuit_breaker", {})[f] = v
                    changed = True
                else:
                    log.append("[operator] Skipped unknown circuit_breaker field: " + str(f))
        elif isinstance(agents.get(name), dict):
            for f, v in fields.items():
                if f not in ALLOWED_AGENT_FIELDS:
                    log.append("[operator] Skipped unknown field: %s for %s" % (f, name))
                    continue
                if f in TIGHTEN_ONLY:
                    current = agents[name].get(f) or 0
                    if isinstance(v, (int, float)) and isinstance(current, (int, float)) \
                            and v > current > 0:
                        log.append("[operator] BLOCKED: %s can only decrease (%s -> %s)" % (f, current, v))
                        continue
                agents[name][f] = v
                changed = True
        else:
            log.append("[operator] Skipped unknown agent: " + str(name))
    return changed


# The ENGINE_RATCHET demonstration's three one-way fields and the loosened
# values. Restored from what this process saw before the probe.
def ratchet_fields(config):
    oa = config.setdefault("circuit_breaker", {}).setdefault("output_admissibility", {})
    sig = config.setdefault("context_drift", {}).setdefault("signals", {})
    return oa, sig


def install(workdir, config, naab, key, log):
    """Write config as govern.json, signed. Signed in a staging directory, then
    the signature and the file are put in place, the file last and by rename
    (a reload between the two sees the new signature over the old file and is
    rejected without being cached -- cd70a29b -- so the next check takes it)."""
    stage = os.path.join(workdir, "operator", "stage")
    os.makedirs(stage, exist_ok=True)
    with open(os.path.join(stage, "govern.json"), "w", encoding="utf-8") as f:
        json.dump(config, f, indent=2)
        f.write("\n")
    r = subprocess.run([naab, "--signing-key", key, "--sign-governance"], cwd=stage,
                       stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0 or not os.path.exists(os.path.join(stage, "govern.json.sig")):
        log.append("[operator] WARNING: re-signing failed: " +
                   r.stderr.decode("utf-8", "replace").strip()[:300])
        return "sign_failed"
    try:
        shutil.copyfile(os.path.join(stage, "govern.json.sig"),
                        os.path.join(workdir, "govern.json.sig.optmp"))
        os.replace(os.path.join(workdir, "govern.json.sig.optmp"),
                   os.path.join(workdir, "govern.json.sig"))
        shutil.copyfile(os.path.join(stage, "govern.json"),
                        os.path.join(workdir, "govern.json.optmp"))
        os.replace(os.path.join(workdir, "govern.json.optmp"), os.path.join(workdir, "govern.json"))
    except OSError as e:
        log.append("[operator] Failed to write govern.json: " + str(e))
        return "write_failed"
    return ""


def handle(req, workdir, naab, key, state):
    log = []
    detail = {}
    kind = req.get("kind") if isinstance(req, dict) else None
    try:
        with open(os.path.join(workdir, "govern.json"), encoding="utf-8") as f:
            config = json.load(f)
    except (OSError, ValueError) as e:
        return "read_failed", ["[operator] Failed to read govern.json: " + str(e)], detail
    if kind == "adjust":
        if not apply_adjust(config, req.get("adjustments"), log):
            log.append("[operator] No valid changes to apply")
            return "no_valid_changes", log, detail
    elif kind == "ratchet_probe":
        oa, sig = ratchet_fields(config)
        state["orig"] = {"threshold": oa.get("threshold", 0.60),
                         "max_quarantine_streak": oa.get("max_quarantine_streak", 3),
                         "mandate_alignment": sig.get("mandate_alignment", True)}
        detail = dict(state["orig"])
        oa["threshold"] = 0.05
        oa["max_quarantine_streak"] = 99
        sig["mandate_alignment"] = False
    elif kind == "ratchet_restore":
        if "orig" not in state:
            return "bad_request", ["[operator] Nothing to restore: no ratchet_probe was applied"], detail
        oa, sig = ratchet_fields(config)
        oa["threshold"] = state["orig"]["threshold"]
        oa["max_quarantine_streak"] = state["orig"]["max_quarantine_streak"]
        sig["mandate_alignment"] = state["orig"]["mandate_alignment"]
        detail = dict(state["orig"])
    else:
        return "bad_request", ["[operator] Unknown request kind: " + str(kind)[:40]], detail
    return install(workdir, config, naab, key, log), log, detail


def write_result(opdir, rid, status, log, detail):
    tmp = os.path.join(opdir, "result.json.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"id": rid, "status": status, "log": log, "detail": detail}, f)
    os.replace(tmp, os.path.join(opdir, "result.json"))
    with open(os.path.join(opdir, "result.ready.tmp"), "w", encoding="utf-8") as f:
        f.write(rid)
    os.replace(os.path.join(opdir, "result.ready.tmp"), os.path.join(opdir, "result.ready"))


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("workdir")
    ap.add_argument("--naab", required=True)
    ap.add_argument("--signing-key", required=True)
    ap.add_argument("--max-seconds", type=int, default=7200)
    a = ap.parse_args(argv)
    workdir = os.path.abspath(a.workdir)
    opdir = os.path.join(workdir, "operator")
    os.makedirs(opdir, exist_ok=True)
    state = {}
    end = time.monotonic() + a.max_seconds
    while time.monotonic() < end and os.path.isdir(workdir):
        ready = os.path.join(opdir, "request.ready")
        if os.path.exists(ready):
            try:
                with open(ready, encoding="utf-8") as f:
                    rid = f.read().strip()[:64]
                with open(os.path.join(opdir, "request.json"), encoding="utf-8") as f:
                    req = json.load(f)
            except (OSError, ValueError) as e:
                rid, req = "", None
                status, log, detail = "bad_request", ["[operator] Unreadable request: " + str(e)], {}
            else:
                status, log, detail = handle(req, workdir, a.naab, a.signing_key, state)
            for name in ("request.ready", "request.json"):
                try:
                    os.remove(os.path.join(opdir, name))
                except OSError:
                    pass
            write_result(opdir, rid, status, log, detail)
        time.sleep(0.05)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
