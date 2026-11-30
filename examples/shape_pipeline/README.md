# shape_pipeline

A pipeline shape (Bundle 23): the plan -> generate -> validate -> publish line
that multi-step agent work runs on, declared in `govern.json` and run by the
engine with `agent.run_shape("PipelineState", inputs)`.

The shape is the one `govern-template.json` carries as
`_comment_example_PipelineState`, renamed so the loader reads it.
`tests/governance_v4/test_shapes.sh` SH-T checks the two are the same and runs
this program against a local stub.

## What the engine does that the script cannot undo

- **The record is the engine's.** `run_shape` keeps it in one C++ frame; the
  program gets a copy when the run ends. A field is written only from the
  validated output of the stage that owns it (`validation_passed` only from
  `run_tests`), and `inputs` may set only the entry fields (here
  `raw_request`): passing `validation_passed: true` is refused.
- **The order is the shape's.** After each visit the engine runs the first
  eligible stage of its `next`: its reads set, its `requires` true
  (`publish` needs `validation_passed == true`), under its `max_visits`
  (`generate` runs at most 3 times, then the run ends `exhausted`).
- **A changed value clears what was built from the old one.** When `generate`
  rewrites `candidate_code`, the verdict `run_tests` gave the old code is
  cleared, so `publish` cannot ship code nothing validated.
- **The agents are the shape's.** With `exclusive_actors` (the default),
  `agent.create("coder")` is refused: the script cannot reach the shape's
  agents around it.
- **Agents are told the schema, never the clauses.** Each stage's message is
  its reads (JSON) and the keys it must reply with, with their types. The
  `requires`/`ensures` text stays at the terminal.

## What it does not do

- It enforces the process, not the quality of a test. `validation_passed` is
  as honest as `run_tests`; give the validator its own contract (`must_call`,
  `requires`/`ensures`) to hold it to more.
- `inputs` are whatever the script passes.
- Polyglot code inside an `fn:` actor is bounded by the sandbox only
  (CONTRA-013).
- A run needs the VM, from the program's own thread: not under `--tree-walk`,
  not inside an `async fn`, not from an agent's tool or another run's `fn:`
  actor.
- Each run clears its agents' conversations and keeps their drift state and
  turn counts, so an agent's `max_turns` bounds it over every run of the
  shape in the process, and a shape's first run is scored in CDD calibration.

## Run it

```bash
export GEMINI_API_KEY=...          # the agents in govern.json use Gemini
cd examples/shape_pipeline && ../../build/naab-lang run shape_pipeline.naab
```

The run's telemetry (`telemetry.jsonl`, in the directory it is run from) carries one
`PIPELINE_RUN_START`, a `PIPELINE_INPUTS`, a `PIPELINE_VISIT` per stage visit
and a `PIPELINE_RUN_END`: field versions and SHA-256 hashes, never a value.
