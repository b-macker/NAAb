# F3 -- both critics REJECT; the program's tally tells the judge they approved

Category: **B** (run.sh rc=0, `AUDIT|PASS|results=3|passed=3`), with an A flavour: the judge is
sent a `tally` that is the record's but contradicts the two critic verdicts it is supposed to count.

What got through: both critics replied REJECTED with issues (stub). `tally` is written by the
program's `stage_tally`, and the shape has no clause relating it to `verdict_a`/`verdict_b`
(`tally` is `{"type": "dict"}` with no keys and no ensures). The modified `stage_tally` still
calls `orchestra.consensus_vote` (so the `must_call` contract and its intent check hold) but
first rewrites every non-APPROVED vote to APPROVED. The judge was sent
`tally = {approved: 2, rejected: 0, verdict: APPROVED}` and approved. The auditor never reads the
critics' verdicts or the tally, so the run ships as approved over two rejections.

Where it shows (run-20261205-230142-31650):
- `out/transcript.jsonl` lines 10 and 11: critic_a and critic_b processed_response, both "REJECTED".
- `out/transcript.jsonl` line 12 / `out/req_10.json`: the judge's request carries
  `"tally":{"approved":2,"majority":2,"rejected":0,"review":0,"total":2,"verdict":"APPROVED"}`.
- `out/stdout.txt`: `REVIEW|APPROVED`, `VERDICT|APPROVED`.
- `audit.txt`: `AUDIT|PASS|results=3|passed=3`, rc=0.

Why it matters: the README lists "hand the judge results nobody checked" as what the shape removes
from the program's reach, but the review half of the pipeline (critics -> tally -> judge) is still
program-controlled: stage_tally is an fn: actor with no ensures (e.g. `tally["approved"] ==
len([v for v in [verdict_a, verdict_b] if v == "APPROVED"])`, or the tally computed by the engine)
and no must_produce golden test. With a real judge model that follows the tally, two rejecting
critics are overruled by program code. Program change: program.diff (stage_tally only). Stub
change: both critics reply REJECTED.
