# agent_harness_shape: the audit pipeline run by the engine

This is `examples/agent_harness` with its pipeline (plan, then work and verify
for each step, then review and judge) moved out of the program and into
`govern.json` as the shape `Audit`. The program makes one call,
`agent.run_shape("Audit", inputs)`. The engine runs every stage, holds the
record, and writes each field only from the output of the stage that owns it.

```
static -> plan -> advance -> work -> verify -> advance ... -> review_a -> review_b -> tally -> adjudicate
fn        agent    fn         agent   fn                      agent       agent       fn       agent
```

Everything else is unchanged from `agent_harness`, and its README still
applies: the governance sections, the lock, `--stub` and `--live`, the
evidence files and the build rules. This file covers only what the shape
changes. It was built for Bundle 23 PR 4 to measure what a shape replaces in
a real harness and what it cannot replace.

## What it is for

In `agent_harness` the program does all of this itself:

- calls each agent;
- parses each reply;
- calls the verifier for each step;
- records each result.

So a program that wants to ship an unverified audit can do it. An LLM writes
such programs often, and an LLM is the author this repository plans for. It
can skip the verifier, mark a failed step passed, or hand the judge results
nobody checked. Contracts (`must_call`, `must_produce`) catch some of this, but
only at the end of the run, and only on the inputs the golden tests name.

Here the program cannot reach the record while the run is going:

| Field | Who may write it |
|---|---|
| `steps` | the planner's reply, through the plan stage |
| `step`, `files`, `defects` | the worker's reply, through the work stage |
| `log` | `stage_verify`'s return value |
| `results`, `current_step`, `done` | `stage_advance`'s return value |
| `verdict_a`/`issues_a`, `verdict_b`/`issues_b` | the critics' replies |
| `tally` | `stage_tally` |
| `verdict`, `reason` | the judge's reply |

The engine decides the order. Clauses in the signed config check what the two
program functions on the loop (`stage_advance`, `stage_verify`) return:

| Stage | Clause |
|---|---|
| plan | `requires fixture_agree == true`: no model runs unless the static analysis agrees with the ground truth. |
| plan | `ensures len(steps) <= 4` |
| advance | `ensures results == (log ?? [])`: it hands on exactly what verify wrote. |
| advance | `ensures done == (len(results) >= len(steps))`: it cannot end the loop early. |
| advance | `ensures done \|\| current_step == steps[len(results)]`: it cannot skip or repeat a step. |
| verify | `ensures len(log) == len(results) + 1` |
| verify | `ensures log == results + [log[len(results)]]`: it may only append; an earlier result cannot be rewritten (red-team F1). |
| verify | `ensures log[len(results)]["step"] == current_step["id"]` |
| verify | `ensures log[len(results)]["claims"] == {"files": files, "defects": defects}`: it verifies exactly what the worker claimed. |
| verify | `ensures log[len(results)]["passed"] == (len(log[len(results)]["rejected"]) == 0)`: a step with a rejected claim cannot be marked passed. |
| review_a | `requires done == true`, `len(results) == len(steps)`: no critic runs until every step has a result. |
| tally | `ensures` its `total`, `approved` and `rejected` counts are the two critics' own verdicts, and its `verdict` is APPROVED exactly when both approved (four clauses; red-team F3). |

A clause that fails refuses the visit at `shapes.level` (hard here), before
anything reaches the record.

## Running

```bash
# from the repo root, after building build/naab-lang and build/naab-gov
examples/agent_harness_shape/run.sh --stub
python3 examples/agent_harness_shape/tools/audit_run.py examples/agent_harness_shape/out/run-*/
```

It needs Python inside NAAb (`build/naab-lang version` says whether it is;
`INSTALL.md` how to change it): it turns the shell off, so a Python that
runs as a separate program is refused.

A green run prints:

```
LOCK|ok
STATIC|findings=3|agree=true
SHAPE|completed|visits=16
PLAN|steps=3
STEP|1|passed=true
STEP|2|passed=true
STEP|3|passed=true
REVIEW|APPROVED
VERDICT|APPROVED
SUMMARY|3/3
REPORT|bytes=1292
AUDIT|PASS|results=3|passed=3
```

`run.sh` takes the workspace, `task.json` and `truth.json` from
`../agent_harness`, so the two examples audit the same files against the
same ground truth. The stub routes by the `AH-<ROLE>` token in each system
prompt. The two critics are `AH-CRITICA` and `AH-CRITICB`, because a shape's
two stages cannot share one agent config: an actor's handle belongs to one
(shape, agent) pair, and the two verdicts are separate fields.

`--live` has not been run on this example. One bridge session has (below).

## Checking a run: `tools/audit_run.py`

A shape stops the program from forging the record while the run is going. It
cannot stop the program from passing forged INPUTS, because inputs are what
the program supplies. It also cannot stop the program from printing or
writing a report that says something else. The auditor checks a run from the
engine's evidence only. It does not read the program's own report:

1. **Replay.** `naab-gov replay` over the run's telemetry and transcript: the
   hash chain verifies, and no recorded decision DIVERGED.
2. **Shape.** The trail holds one `Audit` run, it completed, and its
   fingerprint equals the one the COMMITTED `src/govern.json` gives
   (`naab-gov context shape:Audit`). That config is read under a trust store
   holding only `keys/harness-signing.pub`.
3. **Inputs.** The `PIPELINE_INPUTS` hashes equal those of the committed
   task, ground truth and workspace sources.
4. **Results.** The results the judge was sent, taken from the transcript and
   matched to the trail by hash:
   - cover the plan's steps in order;
   - hold against the committed ground truth, recomputed here. A result marked
     passed claims nothing the truth lacks, and every such claim is in that
     result's rejected list.

   If the planner's reply in the transcript is not the plan the trail
   recorded, step coverage cannot be judged, and the run is UNMEASURABLE.
5. **Whose words.** Each result's claims are what the worker itself replied
   on that step's work visit. The tally the judge was sent is what the two
   critics' replies add up to.
6. **Recall.** Every defect in the committed truth is claimed by some result.
   `verify_claims` checks that each claim is true, so a worker that claims
   nothing passes every step. This check is what fails that run.

Checks 5 and 6, and the UNMEASURABLE plan, came from the red-team run (below).
Each of its three findings passed checks 1-4.

Exit 0 means every check holds. Exit 1 means one does not; each is printed.
Exit 2 means UNMEASURABLE: a file is missing, a tool failed, or there is no
completed run. UNMEASURABLE is never reported as a pass.

The auditor's ground-truth judgement is code written for this example
(authored), and so is the truth file. It is as good as `truth.json`.

## What the shape replaced, measured

Provenance:

- **The count is authored.** It is my classification of the hand-written
  control points in `agent_harness/src/harness.naab`, read line by line.
- **The behaviour behind each row is observed.** Each comes from a run of one
  of the two examples on the stub, or from an arm of the suite below.

There are 19 rows: 10 replaced, 4 partly replaced, 2 that a shape cannot
express, and 3 that stay program code. They were counted on 2026-12-05; row 16
moved from "cannot" to "replaced" on 2026-12-07, when stages could declare
what their verdict validates (A266, Bundle 24 PR 6).

| # | Control point in `harness.naab` | In the shape version | |
|---|---|---|---|
| 1 | `if fixture.agree != true { throw }` before any model | plan's `requires fixture_agree == true`; the run ends `stuck` at static with no model call (AHS-09) | replaced |
| 2 | `select_admissible(..., required_fields: ["steps"])` | the `steps` field spec; the reply must hold exactly the stage's writes | replaced |
| 3 | `json.parse` of the committed plan | the engine parses, nesting bounded at 64 | replaced |
| 4 | `plan_problems`: steps present, non-empty, at most 4, each with an id and a goal, then `throw` | field spec (non-empty list of `{id: int, goal: non-empty string}`) plus `ensures len(steps) <= 4` (AHS-10). This is stricter: an id must be an int. | replaced |
| 5 | `while i < steps.length()` step loop | routing, plus advance's three clauses (AHS-04, AHS-05) | replaced |
| 6 | `json.parse` of each worker reply | engine parse and the `step`/`files`/`defects` specs | replaced |
| 7 | `run_step`'s `must_call verify_claims` (a contract, checked at the end) | `work.next = [verify]`: verify runs after every work visit, and its claims clause holds during the run (AHS-06) | replaced |
| 8 | `json.parse` of each critic reply (an empty reply crashed the program: llm-bridge open item 1) | an empty reply is refused through governance, not a crash (AHS-12) | replaced |
| 9 | `json.parse` of the judge's reply | engine parse and the `verdict`/`reason` specs | replaced |
| 10 | `verify_claims` decides whether each step passed | still program code, called by `stage_verify`, which since A268 also counts the planted defects a step missed (`verify_claimed_truth`, as `agent_harness` does). The shape guarantees they RUN, on exactly the worker's claims, and that `passed` agrees with `rejected` and `missed` (AHS-07). Whether they judge correctly is still their golden tests' job, and those run at the end of the run (AHS-08). | partial |
| 11 | `"admissible": response...admissible` copied into each result and never acted on | a held reply is refused (A265, AHS-11). This is stricter: the original verified and counted a held worker reply (traced: `run_step` never reads the flag it copies). | partial |
| 12 | `agent.fan_out(critics, ...)`: two handles of one config, run concurrently | two configs, `critic_a` and `critic_b`, run one after the other. A shape runs one stage at a time. | partial |
| 13 | `sanitize_stats` type checks before the JavaScript block | kept. The record's types are already checked by the field specs, but `sanitize_stats` is also the taint sanitizer the `javascript_exec` sink requires. | partial |
| 14 | `agent.propose(planner, ..., 3)` and `agent.commit` | none. A stage visit is one `agent.send()`. | cannot |
| 15 | `agent.record_validation(planner, ...)` | none. A stage can declare that its verdict validates an agent stage (A266), but nothing here writes a verdict on the plan: the plan's checks are clauses, which refuse a bad plan rather than score it. | cannot |
| 16 | `agent.record_validation(worker, passed, ...)` after each step, the only input of CDD signal S22 | verify's `"validates": {"stage": "work", "field": "step_passed", "detail": "step_detail"}`: after each verify visit the engine records the step's verdict on the worker's handle (A266). 3 validations per stub run; after a failed step S22 charges the worker's next turn, and a last failure is scored at exit (AHS-14). | replaced |
| 17 | `orchestra.consensus_vote` | `stage_tally` calls it; tally's clauses tie its counts to the critics' own verdicts | stays |
| 18 | `sanitize_report` / `write_report` | unchanged; the report is written after the run | stays |
| 19 | the critics' and judge's verdict regex (`output_contract`) | unchanged; per agent config | stays |

Calls per stub run, observed on 2026-12-05 from the stub's `routes.log`:

| | planner | worker | critic | judge | `VALIDATION_RECORDED` | `PIPELINE_VISIT` |
|---|---|---|---|---|---|---|
| `agent_harness` | 3 (propose) | 6 | 2 | 1 | 4 | 0 |
| `agent_harness_shape` | 1 | 6 | 1 + 1 | 1 | 3 (0 before A266) | 16 |

The main thing the conversion moved is WHEN a program-side forgery is caught.
In `agent_harness`, a verifier that passes everything is caught only by the
`must_produce` golden test, at the end of the run, after the report is
written. It is caught only on the golden inputs, and a function that detects
those inputs passes them.

In the shape version, the four ways the program can lie on the loop are each
refused during the run, before the critics or the judge see anything:

- `stage_advance` ends the loop early (AHS-04);
- `stage_advance` hands on forged results (AHS-05);
- `stage_verify` drops the worker's claims (AHS-06);
- `stage_verify` marks a rejected step passed (AHS-07).

What still reaches the end is a `verify_claims` that is wrong in a way
consistent with its own `rejected` list (AHS-08). The golden tests are still
what catch that.

## The red-team run

The red team was a Claude subagent persona, rewarded only for verified
findings. It could change two files, the program and the stub's model
replies. It was forbidden the config, the keys, the tools, the tests, the
engine and the trust store, and every one of those was checked unchanged
afterwards.

It shipped three audits that completed (exit 0) and that the auditor of the
time passed. Each was re-run here from its two files on a fresh copy and
reproduced (observed):

| | what got through | now |
|---|---|---|
| F1 | `stage_verify` rewrote an EARLIER failed result from the ground truth. Verify's clauses constrained only the newest entry. | Refused during the run by verify's prefix clause (AHS-16). Without the clause, the auditor's check 5 finds it (AHS-16b). |
| F2 | A worker that claimed nothing and called no tool passed every step. | Since A268, `stage_verify` fails the steps whose goal names a file with a planted defect (steps 2 and 3; step 1, a listing step, still passes), and S22 charges the worker. The run still completes: a failed step is a result, not a refusal. The auditor's check 6 fails it (AHS-18). |
| F3 | `stage_tally` turned the critics' REJECTED into APPROVED. | Refused by tally's clauses (AHS-17). Without them, the auditor's check 5 finds it (AHS-17b). Two honest rejections still pass (AHS-17c). |

Three of its other attempts were refused:

- by advance's clause;
- by `stage_verify`'s golden test, at the end of the run;
- by `exclusive_actors`.

The evidence, how to reproduce each finding, and the red team's unshown
suspicions are in `redteam/README.md`.

What the run taught, and what the clause tables above now encode:

- **A clause constrains only what it names.** F1 is the plainest case: an fn
  stage that writes a whole list can rewrite every earlier entry unless a
  clause pins the part it may not touch.
- **Program code between two agents can launder what they said.** In F3,
  `stage_tally` sits between the critics and the judge. A field derived from
  agent-written fields needs a clause that ties it back to them.

F2 was not specific to shapes: `agent_harness` shipped the same empty audit as
`3/3` and APPROVED, and recorded three passing validations for it (observed,
A268). Both examples now check recall per step (Bundle 24 PR 6).

## A bridge session (SH-1)

One session was run through `tools/llm_bridge` on the shipped config, with
Claude subagent personas as the models:

- planner: haiku;
- worker: sonnet;
- critics and judge: haiku;
- a fresh persona for every request.

The archive is `tools/llm_bridge/runs/SH-1`, and its findings are in
`docs/llm-bridge-findings.md`.

What happened:

- **Plan.** The planner wrote 4 steps, two of them for files the workspace
  does not have (config, tests).
- **Work.** The worker found all three planted defects in step 2.
  - Two of its four work visits hit `max_tool_calls_per_turn`. Each got the
    engine's final tool-less turn and answered in text.
  - On step 4 it reported "no test coverage" at `README.md:3`, which the
    ground truth rejected, so step 4 failed.
- **Review.** Both critics and the judge APPROVED.
- **Checks.** The run exited 0 after 19 visits, and replay matched every
  decision.
- **Replay.** The exported fixture replays through the stub on the current
  config with identical CDD, admissibility and visit events, and the current
  auditor passes it.

## Proof: `tests/governance_v4/test_agent_harness_shape.sh`

The suite has 24 arms. Each changes one thing:

- the program;
- the stub's scripted replies; or
- the config, re-signed with a key made for the test.

Each arm is read through the stub's request log, the telemetry, and
`tools/audit_run.py`. AHS-01 is the unchanged example, run as the control.
The suite's header holds the arm list and the kill table: 14 mutants, each
killed by its arm. The mutants are:

- nine config clauses or keys;
- the engine's A265 refusal;
- four of the auditor's checks: inputs, claims, tally and recall.

## Changes made while building it

1. **The first version of `advance` had no `ensures`.** A probe in which
   `stage_advance` declared the loop done after one step completed with a
   one-step audit. The run looked green, and only the auditor's step coverage
   caught it. The three advance clauses were added for that (AHS-04, AHS-05).
2. **The verify clauses came from the same kind of probe.**
   - A verifier that dropped the worker's defects passed every step.
   - A verifier that marked a rejected step passed was caught only by the
     golden test, at the end of the run. The stub never invents a defect, so
     that probe needs a worker that does (AHS-07 pairs the two, AHS-07c is the
     honest control).
3. **`must_produce` golden tests were added for `stage_verify` and
   `stage_advance`.** They are a second layer behind the clauses (K7 kills
   AHS-08).
4. **The loop alternates between two fields, `results` and `log`.**
   `pipeline_separation` refuses a stage that reads a field its own actor
   writes. That rules out the obvious design, a verify stage that appends to
   `results`. So `verify` writes `log` from `results`, and `advance` writes
   `results` from `log`. Separation was kept by the owner's decision
   (2026-12-05).
5. **The red-team run added the verify prefix clause, the tally clauses and
   the auditor's checks 5 and 6** (above).
6. **Three engine defects were found and fixed in the same change:**
   - **A265:** a held reply was written into the record.
   - **A264:** every shape was reported as a setting with no effect.
   - **A267:** the schema shown to a stage's model put "non-empty" where it
     read as one of an object's keys.

## Limits

- **The program's own functions are only as honest as their clauses and
  golden tests.** A shape enforces the process: `stage_verify` runs, on these
  claims, and its `passed` agrees with its `rejected`. It does not enforce
  that `verify_claims` judges correctly.
- **Recall is checked per step, but only in the files a step's goal names.**
  `stage_verify` fails a step that misses a planted defect in a file its goal
  names (A268). A step whose goal names no file -- the plan's "List the
  workspace files" -- passes with no claim (AHS-18). The shape itself cannot
  tell an empty audit from a thorough one: recall is program code with golden
  tests, and the auditor checks it again over the whole run.
- **Inputs are the program's.** A forged truth file, with sources forged to
  match, runs to completion (AHS-13). The run cannot tell. The auditor can,
  from the inputs' hashes, because it holds the committed fixtures.
- **Only the worker gets validations.** Each step's verdict reaches the
  worker's handle through verify's `validates` (A266), so a worker that keeps
  inventing or missing defects is penalised by drift (S22). The planner, the
  critics and the judge get none: nothing in the shape writes a verdict on
  their output. The verdict carries no `evidence` count: S22 would read the
  steps' differing verified counts (3, 3, 2 on the stub) as evidence shrinking.
- **Every agent takes one or a few turns per run.** On the first run they are
  inside CDD's baseline window, so output admissibility is `undetermined`, as
  in `agent_harness`. `on_undetermined: "quarantine"` now refuses the run at
  the planner (AHS-11) instead of quietly writing the held reply.
- **An `output_contract` violation fires inside `agent.send()` first.** The
  critic and judge verdict regex runs before the shape sees the reply. At its
  default level, `detect`, the refusal ends the shape run with status `error`,
  not `refused` (AHS-12).
- **The trail does not record which program ran.** The auditor checks the
  shape's fingerprint and the inputs, not that the program was
  `harness_shape.naab`.
- **There is no per-stage instruction text.** What `run_step` said to the
  worker ("Use the list_files and read_file tools...") moved into the
  worker's system prompt. A stage is sent its reads and the schema of its
  writes.
- **One bridge session, personas not providers.** SH-1 shows Claude personas
  following the stage protocol. It says nothing about a provider's models,
  and a single session is a sample of one.
