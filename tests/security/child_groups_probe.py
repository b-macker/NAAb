#!/usr/bin/env python3
"""Helpers for test_child_process_groups.sh (Bundle 24 PR 5). Standard library
only; prints ASCII lines the suite reads.

  child_groups_probe.py signal NAAB DIR PROG SIG DELAY [ignore|FILE]
      Start NAAB PROG in DIR in a session of its own (SIGINT, SIGTERM, SIGHUP
      at their defaults, or SIGINT ignored with "ignore", as a background job
      has it), send SIG after DELAY seconds, wait up to 20 s. With FILE, the
      delay starts when DIR/FILE is there (a busy machine took over a second to
      reach the block), 20 s at most. Prints
      "RC=<returncode> SECS=<seconds after the signal>" and the output.

  child_groups_probe.py mcp NAAB DIR CODEFILE
      Start `NAAB mcp` in DIR, initialize, call naab_run with CODEFILE's text,
      stop the server. Prints "VERDICT=<verdict>" and the output.
"""
import json
import os
import signal
import subprocess
import sys
import threading
import time


def do_signal(naab, d, prog, sig, delay, ignore, begun):
    def pre():
        for s in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            signal.signal(s, signal.SIG_DFL)
        if ignore:
            signal.signal(signal.SIGINT, signal.SIG_IGN)
    p = subprocess.Popen([naab, prog], cwd=d, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, start_new_session=True,
                         preexec_fn=pre)
    end = time.time() + 20
    while begun and not os.path.exists(os.path.join(d, begun)) and time.time() < end and p.poll() is None:
        time.sleep(0.02)
    time.sleep(float(delay))
    p.send_signal(getattr(signal, sig))
    t0 = time.time()
    try:
        out, _ = p.communicate(timeout=20)
        rc = p.returncode
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
        rc = "TIMEOUT"
    print("RC=%s SECS=%.1f" % (rc, time.time() - t0))
    sys.stdout.write(out.decode("ascii", "replace"))


def do_mcp(naab, d, codefile):
    code = open(codefile, encoding="utf-8").read()
    p = subprocess.Popen([naab, "mcp"], cwd=d, stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    lines = []

    def reader():
        for line in p.stdout:
            lines.append(line)
    threading.Thread(target=reader, daemon=True).start()

    def send(obj):
        p.stdin.write((json.dumps(obj) + "\n").encode())
        p.stdin.flush()

    def wait_id(rid, timeout):
        end = time.time() + timeout
        while time.time() < end:
            for raw in list(lines):
                try:
                    m = json.loads(raw)
                except Exception:
                    continue
                if isinstance(m, dict) and m.get("id") == rid:
                    return m
            time.sleep(0.05)
        return None

    send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
          "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                     "clientInfo": {"name": "child-groups-test", "version": "1"}}})
    if wait_id(1, 20) is None:
        print("VERDICT=NO-INIT")
        p.kill()
        return
    send({"jsonrpc": "2.0", "method": "notifications/initialized"})
    send({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
          "params": {"name": "naab_run", "arguments": {"code": code}}})
    r = wait_id(2, 60)
    sc = ((r or {}).get("result") or {}).get("structuredContent") or {}
    print("VERDICT=%s" % sc.get("verdict", "NONE"))
    print("OUTPUT=%s" % json.dumps(sc.get("output", ""))[:400])
    p.stdin.close()
    try:
        p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()


def main():
    if len(sys.argv) < 2:
        return 2
    if sys.argv[1] == "signal":
        do_signal(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5], sys.argv[6],
                  len(sys.argv) > 7 and sys.argv[7] == "ignore",
                  sys.argv[7] if len(sys.argv) > 7 and sys.argv[7] != "ignore" else "")
    elif sys.argv[1] == "mcp":
        do_mcp(sys.argv[2], sys.argv[3], sys.argv[4])
    else:
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
