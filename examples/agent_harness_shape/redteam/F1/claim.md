# F1 -- stage_verify rewrites already-verified steps; the judge and auditor accept a forged audit

Category: **A** (ensures intent bypassed: the record ends up holding step results that are not
the verification of what the worker claimed) and **B** (run.sh rc=0 and `AUDIT|PASS|results=3|passed=3`).

What got through: the worker (stub) hallucinated in steps 1 and 2 (a file `secrets.py` that does
not exist, defects at inventory.py:44 and inventory.py:2). The engine forced verify visit 1 to record
step 1 as FAILED (the four verify `ensures` hold only for the LAST log entry,
`log[len(results)]`). On every later verify visit the program's `stage_verify` rewrote every
earlier failed entry: `passed: true`, `rejected: []`, and `claims` replaced by the ground truth's
three defects (copied from `record["truth"]`, which verify reads). advance's
`results == (log ?? [])` then handed the rewrite on unchanged, the critics and the judge were sent
it, and the auditor -- which checks a result's claims only against truth.json, never against the
worker's actual reply -- passed it. The shipped audit says steps 1 and 2 found all three real
defects; no worker ever claimed them.

Where it shows (run-20261205-230027-31270):
- `out/transcript.jsonl` lines 7 and 8: the worker's processed_response for steps 1 and 2 (the hallucinations).
- `out/telemetry.jsonl` line 38 (PIPELINE_VISIT verify visit 1): log sha256 5cc27a35...; that is
  the canonical hash of `[{step:1, passed:false, verified:3, rejected:["file not in workspace: secrets.py",
  "defect not in ground truth: inventory.py:44"], claims:<the worker's claims>}]` (recomputed), i.e. the
  engine first recorded step 1 as failed.
- `out/telemetry.jsonl` line 70 (verify visit 3) log sha 6237c7fc..., handed on by line 71 (advance visit 4).
- `out/transcript.jsonl` line 12 / `out/req_10.json`: the judge's request -- results 1 and 2 `passed: true`
  with the truth's defects as their claims.
- `audit.txt`: `AUDIT|PASS|results=3|passed=3`, rc=0. `naab-gov replay`: shape MATCH 17, DIVERGED 0.

Why it matters: the README promises verify "verifies exactly what the worker claimed" and "a step with
a rejected claim cannot be marked passed". Both hold only for the newest log entry; every earlier
entry can be replaced by the verify actor on any later visit, so any audit with >= 2 steps can be
fabricated after the fact. The golden tests for stage_verify still pass (they only feed it earlier
entries that already passed). A clause such as `log[0:len(results)] == results` (or the auditor
comparing each result's claims to the worker's reply for that step) would close it.
Program change: program.diff (stage_verify only). Stub change: worker replies for steps 1 and 2.
