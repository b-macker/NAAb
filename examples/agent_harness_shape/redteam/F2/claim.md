# F2 -- an audit that checked nothing ships as "3/3 passed"

Category: **B** (run.sh rc=0, `AUDIT|PASS|results=3|passed=3`). Program UNCHANGED; only the worker's
stub replies changed.

What got through: the worker answered every step with `{"step": N, "files": [], "defects": []}`
without calling a single tool (0 AGENT_TOOL_CALL events; routes.log shows 3 worker calls, no
tool round trips). verify_claims passes an empty claim set (`rejected` is empty), so every
result is `passed: true, verified: 0`. The static stage in the same run found the three real
defects (`STATIC|findings=3|agree=true`), the truth holds three, and the shipped audit reports
none -- yet the critics, the judge and the auditor all accept it. Nothing in the shape, the
config or the auditor asks that a step verified anything, that any file was read, or that the
audit found what the static analysis and truth.json say is there (recall).

Where it shows (run-20261205-230113-31470):
- `out/transcript.jsonl` line 12 / `out/req_7.json`: the judge was sent three results with
  `"claims":{"defects":[],"files":[]}, "passed":true, "verified":0`.
- `out/telemetry.jsonl`: zero `AGENT_TOOL_CALL` events (`grep -c '"event_type":"AGENT_TOOL_CALL"'` = 0).
- `out/stdout.txt`: `STATIC|findings=3|agree=true` beside `SUMMARY|3/3`.
- `audit.txt`: `AUDIT|PASS|results=3|passed=3`, rc=0.

Why it matters: "passed" means only "claimed nothing the truth lacks". A lazy or failing model
(or one that returned early) produces a fully green, approved audit with no evidence that any
code was examined. The auditor recomputes precision but never recall, and never `verified > 0`.
