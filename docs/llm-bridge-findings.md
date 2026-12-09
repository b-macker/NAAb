# llm_bridge findings

What the archived runs under `tools/llm_bridge/runs/` show. The tool is
described in `tools/llm_bridge/README.md`.

The runs were made by another session (`claude/busy-thompson-lkdn8c`). Each of
its findings is a claim until checked, so every row below says what it rests on:

| tier | meaning here |
|---|---|
| **replayed** | its fixture was replayed through `tests/helpers/agent_stub.py` against the harness and binary at master `050cc9fe`, and the stated outcome (exit code, telemetry events, step verdicts) came back. This verifies what governance did with those replies; it does not re-verify how the replies were produced |
| **claimed** | stated in the run's commit message and not independently checked |

Provenance of the model replies: they are **authored by the bridge's
director**, Claude subagent "personas" told which role to play (see
`persona_preamble.txt`), not responses from a provider API. Token counts are
**estimates** (`ceil(max(words*1.3, chars/4))`) and thinking is unreported, so
any finding that rests on S8, S9, S12 or S23 rests on the estimate. S9 cannot
fire at all through the bridge.

## Runs

| run | worker | config | archived exit | replay exit | what happened | tier |
|---|---|---|---|---|---|---|
| A1 | haiku | shipped | 1 | 1 | Worker made 4 tool calls, which is its `max_tool_calls_per_turn`. The tool loop ended (`AGENT_TOOL_LOOP_END exit_reason=max_tool_calls_per_turn`) **without a final model turn**, so the content was empty (`RESPONSE_SUPPRESSED`). The harness then died on `json.parse("")` at audit step 1 | replayed |
| B1 | opus | shipped | 1 | 1 | same as A1 | replayed |
| C1 | sonnet | shipped | 1 | 1 | same as A1 | replayed |
| D-A1 | haiku | budget 8 | 1 | 1 | Worker answered in prose; the output contract refused it (`CONTRACT_VIOLATION`), program ended with "output contract violation". Claimed: a true catch, with a persona-memory confound | replayed (outcome) |
| D-B1 | opus | budget 8 | 0 | 0 | Step 1 exact; steps 2-4 failed validation (S22, extra findings rejected by the closed-world ground truth); step 4 quarantined at coherence 0.52 (`OUTPUT_INADMISSIBLE`); verdict REJECTED. Claimed: S10 + S15 fired on the plan-driven topic shift, and critics and judge cited `admissible=false` | replayed (outcome) |
| D-C1 | sonnet | budget 8 | 1 | 1 | Steps 1-2 passed, 3-4 failed validation. Both critics' replies were refused by the output contract (`CONTRACT_VIOLATION` x2). Under `agent.fan_out` a refusal reaches the script as `{error, success:false, content:""}`, and the harness died on `json.parse("")` | replayed |
| D-S1 | opus | budget 8 | 0 | 0 | D-B1's models with style profiles; verdict REJECTED. Claimed: no profile changed a JSON-mandated reply, so style is not measurable through this harness | replayed (outcome) |
| SH-1 | sonnet | shipped (`agent_harness_shape`) | 0 | 0 | The shape example (Bundle 23 PR 4). Planner (haiku) planned 4 steps, two for files the workspace lacks. Worker found all 3 planted defects at step 2; 2 of 4 work visits hit `max_tool_calls_per_turn` and answered in the granted final tool-less turn; step 4 claimed `README.md:3` ("no tests"), rejected by ground truth. Critics and judge (haiku) APPROVED. 19 visits, replay MATCH on every check. | live run in this session; fixture replayed (events identical, 35 of 35) |

"budget 8" is the one named deviation `worker-tool-budget-8`
(`agents.worker.max_tool_calls_per_turn` 4 -> 8, made in `patch_config.py`). It
LOOSENS the shipped governance and was chosen because every shipped-config run
ended at step 1. D-* runs are never pooled with A1/B1/C1.

Reproduce a row (needs `build/naab-lang`; prints the exit code and writes
`RUN_DIR/harness/out/telemetry.jsonl`):

```bash
tools/llm_bridge/run_harness.sh /tmp/rp-A1 --replay tools/llm_bridge/runs/A1/fixture.json
tools/llm_bridge/run_harness.sh /tmp/rp-DC1 --replay tools/llm_bridge/runs/D-C1/fixture.json --deviation worker-tool-budget-8
```

SH-1 differs from the rows above in four ways:

- **Its own session.** It was made in the session that built the shape
  example, on 2026-12-06. It is not one of the other session's runs.
- **Persona memory.** Each request went to a fresh persona, so no persona
  remembered an earlier request.
- **Two halves.** A first attempt was killed by the director's background
  time limit after request 10. A second run's requests 1-10 were compared
  with the first's, all ten were identical, and the first's replies were
  served again (`runs/SH-1/meta.json`).
- **The renderer changed mid-session.** It now shows a request in which the
  caller forbade tool calls (the engine's final turn sends
  `functionCallingConfig: NONE`). Before the change it did not show this, so
  a persona could answer the final turn with a tool call, which no provider
  returns. `respond` now refuses one.

What SH-1 shows:

- **Item 2's decision held under persona output** (observed, one session).
  Twice a worker spent its 4-call budget, got the final turn, and answered
  in JSON that the shape accepted. A1, B1 and C1 died at exactly this point.
- **Item 1 has another route in the shape version.** An empty reply there is
  refused through governance, not crashed on
  (`test_agent_harness_shape.sh` AHS-12, stub only). In `agent_harness` it
  is still open.
- **A later work visit sees earlier visits' answers, not their tool
  exchanges.** The history carried from visit to visit holds each visit's
  final reply only. Two worker personas remarked that the earlier answers
  were "unverified" and re-listed or re-read files.
- **Review approved a run with a failed step.** Both critics and the judge
  approved, calling step 4's rejection the verifier working. Whether a
  failed step should block the verdict is the example's design, not
  governance's.
- **Hand-back versus reply.** On 4 of 15 requests (requests 6, 8, 10 and 11,
  all from sonnet workers), the persona's hand-back was a note ABOUT its
  reply. The served reply was its pre-nudge text, as the README's extraction
  rule says. Before this session that was documented only for haiku.

## Open items

1. **The harness crashes on an empty reply** (`examples/agent_harness/src/harness.naab`,
   `json.parse(response.get("content"))` at the worker step, and
   `json.parse(responses.get(i).get("content"))` over the `fan_out` critics).
   Two routes reach it, both replayed: the worker spending its whole tool budget
   (A1, B1, C1) and a critic's reply refused by its output contract (D-C1).
   Neither checks `success` or empty content. An example of governed agents
   should treat these as a failed step and a void vote. It should not crash.
   **Open; needs a decision on those two semantics.**
2. **Running out of tool budget gives the model no last turn.** At
   `max_tool_calls_per_turn` the loop exits and the model never sees the
   results of its last calls, so the reply is empty. Whether the budget should
   grant one final tool-less turn is a design question: it costs one more model
   call per exhausted budget. **Open.**
   A live living-script run (Gemini, 2026-10-09) showed three empty developer
   replies with 610-1476 output tokens (observed by the reviewer; the run's
   telemetry was not available here, so WHICH budget ended each loop is
   undetermined -- the developer config allows 3 calls per turn and 2 loop
   turns, and both exits produce this shape). Tracing it found the loop's
   other budget misreported: leaving on the `max_tool_loop_turns` bound with
   the model still calling tools kept the loop's initial `text_response` label, so AGENT_TOOL_LOOP_END, the
   transcript and the response dict all called an empty reply a normal
   completion, and `score.py`'s `exit_reason == "text_response"` test counted it
   as a success. It now reads `max_tool_loop_turns`, and RESPONSE_SUPPRESSED
   carries `tool_calls_made`/`tool_loop_exit_reason` with the reason
   `tool loop ended without a final text turn`.
   **Decided 2026-10-09 (project owner): grant the final turn.** When the loop
   stops on `max_tool_calls_per_turn` or `max_tool_loop_turns`, the engine makes
   one more call with the tool definitions kept and tool use forbidden, the
   unexecuted calls answered "not executed"; the call is charged and refused by
   the same budgets as the loop's own. Reported as `tool_loop_final_turn`.
3. **The output contract does not apply to an empty reply.** `agentSend()`
   validates only `if (config && !content.empty() && ...)`
   (`src/stdlib/agent_impl.cpp`, output contract block). The guard has been
   there since the contract was introduced (`99447293`), which records empty
   replies as `RESPONSE_SUPPRESSED` telemetry. Its commit gives no reason for
   exempting them. So a role whose contract requires fields can hand the script
   `""`. Traced, not decided. Making an empty reply a contract violation would
   tighten behaviour, so it needs its own change. **Decided 2026-10-09 (project
   owner): an empty reply is a violation**, and the violation is now enforced
   after the accounting commit (it used to throw before it, so a violating
   reply's call was never counted).

**Replays after both decisions (2026-10-09, observed).** All seven archived
fixtures were replayed against the build carrying them. D-A1, D-B1, D-C1 and
D-S1 came back unchanged (exit, verdict, CONTRACT_VIOLATION and
OUTPUT_INADMISSIBLE counts). A1, B1 and C1 keep exit 1 but end differently: the
worker's final turn is granted, and in a replay its reply comes from the
fixture's queue -- the archived run never made that call, so there is no
recorded reply for it -- which held no text, so the output contract refuses the
empty reply (`CONTRACT_VIOLATION: empty response (the final tool-less turn
after max_tool_calls_per_turn returned no text)`) where the harness used to
die on `json.parse("")`. What a MODEL does with the final turn is therefore
unmeasured by these fixtures; it needs a new bridge run. Item 1 (the harness
crashing on an empty reply) is untouched and still reachable through D-C1's
route (a `fan_out` critic refused by its contract).
