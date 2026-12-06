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
| verify | `ensures log[len(results)]["step"] == current_step["id"]` |
| verify | `ensures log[len(results)]["claims"] == {"files": files, "defects": defects}`: it verifies exactly what the worker claimed. |
| verify | `ensures log[len(results)]["passed"] == (len(log[len(results)]["rejected"]) == 0)`: a step with a rejected claim cannot be marked passed. |
| review_a | `requires done == true`, `len(results) == len(steps)`: no critic runs until every step has a result. |

A clause that fails refuses the visit at `shapes.level` (hard here), before
anything reaches the record.

## Running

```bash
# from the repo root, after building build/naab-lang and build/naab-gov
examples/agent_harness_shape/run.sh --stub
python3 examples/agent_harness_shape/tools/audit_run.py examples/agent_harness_shape/out/run-*/
```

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

`--live` has not been run on this example.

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

There are 19 rows: 9 replaced, 4 partly replaced, 3 that a shape cannot
express, and 3 that stay program code. They were counted on 2026-12-05.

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
| 10 | `verify_claims` decides whether each step passed | still program code, called by `stage_verify`. The shape guarantees it RUNS, on exactly the worker's claims, and that `passed` agrees with `rejected` (AHS-07). Whether `verify_claims` judges correctly is still its golden tests' job, and they run at the end of the run (AHS-08). | partial |
| 11 | `"admissible": response...admissible` copied into each result and never acted on | a held reply is refused (A265, AHS-11). This is stricter: the original verified and counted a held worker reply (traced: `run_step` never reads the flag it copies). | partial |
| 12 | `agent.fan_out(critics, ...)`: two handles of one config, run concurrently | two configs, `critic_a` and `critic_b`, run one after the other. A shape runs one stage at a time. | partial |
| 13 | `sanitize_stats` type checks before the JavaScript block | kept. The record's types are already checked by the field specs, but `sanitize_stats` is also the taint sanitizer the `javascript_exec` sink requires. | partial |
| 14 | `agent.propose(planner, ..., 3)` and `agent.commit` | none. A stage visit is one `agent.send()`. | cannot |
| 15 | `agent.record_validation(planner, ...)` | none (A266) | cannot |
| 16 | `agent.record_validation(worker, passed, ...)` after each step, the only input of CDD signal S22 | none (A266). The original's stub run records 4 validations, this one 0 (AHS-14). | cannot |
| 17 | `orchestra.consensus_vote` | `stage_tally` calls it | stays |
| 18 | `sanitize_report` / `write_report` | unchanged; the report is written after the run | stays |
| 19 | the critics' and judge's verdict regex (`output_contract`) | unchanged; per agent config | stays |

Calls per stub run, observed on 2026-12-05 from the stub's `routes.log`:

| | planner | worker | critic | judge | `VALIDATION_RECORDED` | `PIPELINE_VISIT` |
|---|---|---|---|---|---|---|
| `agent_harness` | 3 (propose) | 6 | 2 | 1 | 4 | 0 |
| `agent_harness_shape` | 1 | 6 | 1 + 1 | 1 | 0 | 16 |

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

## Proof: `tests/governance_v4/test_agent_harness_shape.sh`

The suite has 18 arms. Each changes one thing:

- the program;
- the stub's scripted replies; or
- the config, re-signed with a key made for the test.

Each arm is read through the stub's request log, the telemetry, and
`tools/audit_run.py`. AHS-01 is the unchanged example, run as the control.
The suite's header holds the arm list and the kill table: 9 mutants, each
killed by its arm. The mutants are seven config clauses or keys, the engine's
A265 refusal, and the auditor's input check.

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
5. **Three engine defects were found and fixed in the same change:**
   - **A265:** a held reply was written into the record.
   - **A264:** every shape was reported as a setting with no effect.
   - **A267:** the schema shown to a stage's model put "non-empty" where it
     read as one of an object's keys.

## Limits

- **The program's own functions are only as honest as their clauses and
  golden tests.** A shape enforces the process: `stage_verify` runs, on these
  claims, and its `passed` agrees with its `rejected`. It does not enforce
  that `verify_claims` judges correctly.
- **Inputs are the program's.** A forged truth file, with sources forged to
  match, runs to completion (AHS-13). The run cannot tell. The auditor can,
  from the inputs' hashes, because it holds the committed fixtures.
- **No validation reaches governance** (A266, open). CDD signal S22 never
  fires for the worker, so a worker that keeps inventing defects is not
  penalised by drift. Its steps simply fail.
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
- **Stub only.** The stub tests the governance path, not whether a model can
  follow the stage protocol.
