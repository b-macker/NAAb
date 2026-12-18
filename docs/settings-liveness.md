# Setting liveness: does any test notice when a govern.json setting stops working?

The dead-interpreter gate asks whether each *test* can fail. This asks the same
of each *setting* in `govern-template.json`: drop it, so the engine falls back
to its default, and see whether any test that uses it notices.

First measured 2026-10-03 ([`settings-liveness/results-2026-10-03.json`](settings-liveness/results-2026-10-03.json));
re-measured 2026-11-13 ([`settings-liveness/results-2026-11-13.json`](settings-liveness/results-2026-11-13.json)),
and again the same day with the tool fixed ([`settings-liveness/results-2026-11-13-after-tool-fix.json`](settings-liveness/results-2026-11-13-after-tool-fix.json)).
The run with the fixed tool is the next section, the first re-measurement the
one after it; everything after those describes the first run.

## Re-measured 2026-12-17, and what no test noticed (A167, A321, A322)

The owner chose "untested protections" as the next theme (2026-12-17), with
decisions delegated as for the other theme PRs. Master `1c019a28`; the test
build (`build-mut`) now also builds `naab-lsp` and `naab-verify-audit`, which
carry no hook because neither reads govern.json itself (observed: the removal
variable's name is not in either binary).

<!-- sweep-results:start -->
Every count below is **observed** on master `1c019a28`, classified against
master's template (`docs/settings-liveness/results-2026-12-17.json`). The map
ran all 520 units `run-all-tests.sh` lists. Two were left out as unstable
(`test_telemetry_forward.sh`, `test_timeout_reach.sh`), and
`test_ratchet_property.sh` failed in the copy and loaded no setting. 425 units
load a template setting and were probed. The probe made 1,925 runs in two
slices: the first was stopped by the 2-hour limit at 420 of 425 units, and
the second resumed from the checkpoint.

| | 2026-11-13 (`084ea160` + #378) | 2026-12-17 (`1c019a28`) |
|---|---|---|
| template settings (documentation leaves apart) | 1,535 | 1,298 |
| live | 318 | **404** |
| survives | 268 | 241 |
| broad-only | 948 | 653 |
| unmeasurable | 1 | 0 |

Of the 1,304 settings in both runs:

- **None that was live is live no longer.** 77 became live: 50 from
  broad-only, 27 from survives. The suites that noticed most of them are
  `test_untested_limits.sh` (11), `test_wired_settings.sh` (9),
  `test_custom_patterns_add.sh` (8) and `tests/project_context/edge_case_tests.sh`
  (7, registered since).
- 29 moved from broad-only to survives (a smaller suite now loads them), one
  the other way, and the one unmeasurable setting now survives.
- 249 settings left the template between the runs (218 broad-only,
  29 survives). One was live: `requirements.naming_conventions.enabled`,
  noticed only by `test_nested_unknown_keys.sh`'s warning text, and removed
  by step 3 (#385).
- 11 settings are new, 10 of them live.

The scanner's 310 settings are still not live in this sweep (53 survive,
257 broad-only): it measured master, before `test_scanner_settings.sh`.

**What this PR changes, measured by removal, not by a sweep.** The sweep ran
on master. This PR's tests were checked by removing each setting they pin on
a test build of this change (the kill tables in each suite's header). Ten
settings the master sweep reads as not live now fail an arm when removed:

- `custom_markers`, `function_prefixes` and `banned_commands` (TS-01/02,
  TS-04, TS-06);
- four scanner settings (SS-01..SS-04);
- `python.max_output_size`, `return_type`, `coherence_floor` (UL-14, UL-16,
  UL-17).

`agents.*.allowed_paths` (UL-15) was already live on master, through
`test_a64_untested_paths.sh`.

37 of master's settings leave the template here: 30 broad-only, 5 survive,
and 2 live. The two live ones are `capabilities.filesystem.allow_hidden_files`
and `allow_absolute_paths`. They are noticed only by
`test_inert_capability_keys.sh`, which asserts that their "enforces nothing"
warning fires (A16), so removing the key removes the warning. They are
among the 14 this PR warns about.

- **Tier**: the statuses are screened, as in every run. "Survives" says no
  suite noticed a removal, not that the setting does nothing. "Live" says a
  suite noticed, not that it checks the setting's meaning (the two A16 flags
  above are live through their own inert warning).
- **Direction of error**: unchanged; the tool errs toward "no test notices".
  Helpers without the hook (`libnaab.a`, `naab-lsp`, `naab-verify-audit`)
  and the three units out of the map read as survivors.
- **Re-tracings**: one sweep, one report re-run against master's template
  (the report reads the template from the working tree, which held this PR's
  removals at first). The re-run changed the counts by exactly those 37
  settings.
<!-- sweep-results:end -->

### Four more refusals pinned (step 2, continued)

`tests/governance_v4/test_untested_limits.sh` gains four arms (40 in all), by
step 2's rule: the setting refuses an action, its default is off or weaker,
and November's sweep read it `survives`. Each runs its control first.

| Setting | What the arm shows (observed) | Removed on a test build of this change |
|---|---|---|
| `languages.per_language.python.max_output_size` | a block result larger than the limit is a HARD block; UNMEASURABLE where the block's value never reaches the program (no embedded Python, as on build-windows, whose first run of this arm read FAIL with a control that checked only that the program finished) | UL-14 fails |
| `agents.<name>.allowed_paths` | a read outside the role's paths, under `--agent-id`, is a HARD block | UL-15 fails |
| `contracts.functions.<fn>.return_type` | a return of another type is refused | UL-16 fails |
| `exposure_tracking.coherence_floor` | after a failed validation drops coherence below the floor, the next send is refused and makes no provider call | UL-17 fails |

Each removal turned exactly its own arm red (observed 2026-12-18; with no
removal the suite passes on that build, 40 of 40). The new suites' own
removal tables (`test_traced_settings.sh`, `test_scanner_settings.sh`) are in
their headers.

### The next shortlist: survivors that refuse an action (screened)

Of the master sweep's 241 survivors, the scanner (53) is decided by A322: its
reader is pinned, and its findings stay display-only in a run (the owner's
decision of 2026-12-18). A name filter (`max_`, `min_`, `limit`, `block`,
`level`, `threshold`, `allowed`, `require`, `_floor`; screened) over the rest
picks 69 (the `polyglot_optimization` section left out as tuning). Read by hand, they sort by the test shape each needs; the counts below are checked by a script over the results file. This PR adds
no tests for them; the groups are for the next one.

| Group | Settings | Why the sweep cannot see them | Test shape |
|---|---|---|---|
| **Switches on by default** (5) | `restrictions.privilege_escalation.block_sudo` / `block_su`, `restrictions.resource_abuse.block_fork_bomb`, `restrictions.information_disclosure.block_env_dump` / `block_system_info_leak` | each defaults to `true` (`governance.h`), so removing `"true"` changes nothing | UL-09's: set `false`, its own pattern runs, and another switch's pattern is still refused |
| **Levels** (17) | `level` of `restrictions.code_injection` / `imports` / `privilege_escalation` / `resource_abuse` / `shell_injection`; of `code_quality.no_apologetic_language` / `no_dead_code` / `no_debug_artifacts` / `no_path_traversal` / `no_simulation_markers` / `no_sql_injection` / `no_temporary_code` / `no_unsafe_deserialization` / `drift_detection`; `code_quality.intent_validation.missing_level`; `context_drift.level`; `taint_tracking.cross_block_level` | a test that sets the default level, or asserts only that something refused, cannot tell | UL-07's: `hard` is not passed by `--governance-override`, the default is (each default to be read first) |
| **Simple limits** (3) | `agents.<name>.network_allowed`, `contracts.functions.<fn>.min_arity`, `languages.per_language.shell.max_lines` | no suite sets the restrictive value and asserts the refusal | UL-15 / UL-05's: set against unset, control first |
| **Limits needing a fixture** (4) | `exposure_tracking.max_pipeline_depth`, `codegen.max_nesting_depth`, `temporal_coupling.max_correlation` / `min_events` | nested pipelines, codegen inside codegen, a correlated event series | as above, once the fixture exists |
| **Detection thresholds** (15) | `code_quality.drift_detection.max_*` (10) and `min_param_utilization`, `code_quality.complexity_floor.min_lines_for_check` / `check_naab`, `code_quality.intent_validation.min_function_lines` / `required` | drift needs a saved baseline; the others decide what is checked | a program on each side of the threshold |
| **Scoring and agent-review zones** (5) | `scorers.security_review.red_threshold` / `yellow_threshold` / `threshold_mode`, `scoring.yellow_threshold`, `api.rate_limit` | agent review needs the stub; the REST limit needs a server | `agent_stub.py` routes; one REST arm (429) |
| **Drift and challenge thresholds** (12) | `context_drift.thresholds.*` (7), `circuit_breaker.step_up_*` (4), `circuit_breaker.coherence_correction_threshold` | they move a score, which refuses only through a challenge or the admissibility gate | stub runs that reach the gate; lower priority |
| **Not refusals** (4) | `agent_dispatch.max_concurrent`, `output.max_advisories`, `runtime.gc_threshold`, `limits.code.max_nesting_depth` (decided: a knob, A321) | they schedule, display or tune | none |
| **Done in this PR** (4) | `languages.per_language.python.max_output_size`, `exposure_tracking.coherence_floor` (UL-14, UL-17); `languages.require_explicit`, `exposure_tracking.min_capability_utilization` warned (A321) | | |

The groups are one reading of the names and the defaults (traced only for
the five switches, whose defaults are in `governance.h`). A setting may need
a different shape once its check is read. The other 119 survivors did not
match the filter (most in `context_drift`, 36, and `code_quality`, 30, then
`agents`, `governance_health`, `project_context` and `hooks`), and a refusal
among them is not ruled out.

### Settings no check read (A321)

The name-based sweeps (`test_inert_key_sweep.sh`, step 3) count any mention of
a key outside the loader as a reader. This round traced each FIELD the loader
assigns to a reader in another file. It found 34 template settings no check
read; listing every field assigned under more than one parent, and reading
each check by hand, found 6 more that a shared field name or a reader that
only displays the setting had hidden (`naab-gov context` counting
`banned_commands` read as a use). Every one is classified by the step-3 rule:

| What | Settings | Evidence |
|---|---|---|
| **Wired**, adding only | `languages.per_language.<lang>.banned_commands`, `code_quality.no_placeholders.custom_markers`, `code_quality.no_mock_data.function_prefixes` | verified: before, a shell block running a listed command ran and a custom marker was not refused (exit 0) beside a built-in one refused (exit 3); after, `test_traced_settings.sh` TS-01..TS-06, each beside a control |
| **Warned** at load, out of both templates and init (14) | `languages.require_explicit`, `capabilities.shell.allow_pipes` / `allow_redirects`, `capabilities.network.allow_websockets` / `allow_raw_sockets`, `capabilities.filesystem.allow_hidden_files` / `allow_absolute_paths` / `allowed_extensions` / `max_file_size` / `max_files`, `code_quality.max_complexity.max_nesting_depth`, `agents.<name>.rate_limit.requests_per_minute`, `context_drift.max_contradictions`, `exposure_tracking.min_capability_utilization` | traced to no reader; `test_no_effect_settings.sh` NE-01/NE-02 read them from the baseline's WARNED group |
| **Out quietly** (23) | the fourteen `check_*` switches of `no_oversimplification` and `no_incomplete_logic`, `no_oversimplification.min_function_lines`, `no_placeholders.markers` / `case_sensitive`, `languages.per_language.<lang>.version_hint`, `agents.<name>.stream` / `stop_reason_action` / `retry.retry_on`, `polyglot_optimization.calibration.iterations`, `exposure_tracking.utilization_check_after_turns` | traced; each fails closed (the check runs whatever it says) or guards nothing |

Not wired: `no_placeholders.markers`. `naab-lang init` writes `TEMP` there and
the check ignores case, so honouring the list would refuse every `temp`.
`limits.code.max_nesting_depth` is unread too and was decided earlier (a
knob over the parser's fixed depth limit), so it is left as it is.

The field trace is screened past this point. 429 fields have readers in one
or two files, and a reader that only reports a setting was not separated from
one that decides by it by machine. A new setting read through a field name
another struct shares needs its reader checked by hand.

### The scanner's settings (A322)

A167 left open whether the scanner's 310 settings get tests. They decide
`naab-lang --scan`, `naab-gov scan` and what a governed run's pre-flight
prints, and nothing a run refuses. Most cannot be noticed removed by design:
a check the config does not name is on, at "soft" (`ScannerEngine::isEnabled`,
`getLevel`), so a removed `"enabled": true` or `"level": "soft"` changes
nothing. `tests/scanner/test_scanner_settings.sh` pins the one reader instead
(a level, a switch, a threshold). Tracing it found two defects. The VM's
pre-flight printed advisory findings only, so on every enforce run a finding
`--scan` fails on was silent (observed: exit 0, PASS, nothing printed). And
nine `addIssue()` sites passed a literal `"advisory"`, so a configured
`"hard"` never failed `--scan`. Both are fixed; whether a hard scanner finding
should refuse a run is the owner's call.

## Re-measured with the tool fixed (2026-11-13, #378)

The first re-measurement named three ways the tool read "no test notices"
when it could not tell. This run closes two and labels the third. Master
`084ea160` plus the tool changes; no engine check, test assertion or
template file differs. Every count is **observed** on this run.

What changed in the tool:

- **One removal hook, both readers.** `include/naab/testing/config_mutation.h`
  is called by `loadFromJson()` and by the scanner's own
  `ScannerEngine::loadConfigFromPath()`, so a removal now reaches the
  `scanner` section. `tests/security/test_setting_drop_compiled_out.sh`
  checks the shipped `naab-lang` and `naab-gov` carry neither.
- **Helpers come from the test build.** `naab-gov` is built in `build-mut`
  with the hook. `libnaab.a`, `naab-lsp` and `naab-verify-audit` are still
  the ordinary build; the tool prints that on every run.
- **broad-only is its own status.** A suite that loads 100 or more template
  settings (a whole template or example config; `--broad N`) cannot say a
  setting is tested. A survivor only such suites load is `broad-only`, the
  count October called "untested".
- `probe --settings a.b,c.d` (or `@FILE`) re-probes named settings alone,
  which removes group masking for them.
- `probe --resume` continues a stopped sweep from a checkpoint written after
  every group. This run needed it: with `naab-gov` carrying the hook,
  `test_langconform.sh` went from 0 removable settings to 1,238, and
  background work here is stopped after two hours. The sweep ran in three
  slices.

| | first run today | with the tool fixed |
|---|---:|---:|
| Units mapped / probed | 411 / 328 | 413 / 336 |
| Template settings (enforcement) | 1,534 | 1,535 |
| **live** | 310 | **318** |
| survives (a narrow suite loads it, none noticed) | 1,223 together | **268** |
| broad-only (only whole-config suites load it) | | **948** |
| unmeasurable | 1 | 1 |
| Probe runs | 1,409 | 1,558 |

- **Every setting live before is live now** (310 of 310). Eight more are:
  `codegen.max_code_lines` and `codegen.timeout_seconds` (noticed by
  `test_declared_order_ratchet.sh`, which checks them through `naab-gov`),
  `banned_functions` for cpp, javascript, php and ruby (`test_langconform.sh`,
  also through `naab-gov`), `restrictions.crypto.weak_ciphers`
  (`test_a148_widenings.sh`), and `output.explainer`, new in the template
  since (#377).
- **The scanner section is measured now, and no test notices any of it.**
  All 310 scanner settings were removed in some run: 257 are broad-only and
  53 survive (50 of them loaded by one narrow suite, 3 by two). Before, these
  rows were not evidence either way.
- **The 268 survivors are the list to work from**: a suite written for the
  area loads the setting and does not notice it gone. By section: scanner 53,
  context_drift 51, code_quality 48, restrictions 17, languages 10, agents 8,
  audit 7, circuit_breaker 7, exposure_tracking 7, taint_tracking 7,
  limits 6, governance_health 5, others 42.
- **Unmeasurable: 1**, `environments.*.quality_gate.enabled`, as before. Four
  more removals were asked for and not performed in SOME run (`version`,
  `scanner.version`, `scanner.mode`, `scanner.code_quality.empty_catch.enabled`)
  and performed in another, so they are counted as survivors.

Limits of this run:

- A survivor is still screened, not traced: group masking, a setting at its
  default, and a suite that loads a setting without asserting on it all read
  the same. `probe --settings` settles the first.
- Settings a suite checks only through `naab-lsp`, `naab-verify-audit` or
  `libnaab.a` still read as survivors (the false-"no test notices"
  direction). Nineteen suites name one of the three; which of them check a
  setting only through one was not traced.
- The 100-setting line for "broad" is authored. Eight suites are over it
  (listed in the results file). A narrow suite that loads 99 settings and
  asserts on two still makes the other 97 "survives", not "broad-only".
- The run was three slices, not one process. The checkpoint is refused for
  another map or group size (`test_setting_drop_tool.sh` ST-09, ST-10), and
  the 310 previously live settings all reappearing is the control that the
  joined result is whole.
- **Adversarial pass.** The claim judged most likely wrong was "no test
  notices any scanner setting", because the same claim was withdrawn once
  already. Looked: all 310 rows carry the value that was removed
  (`values_dropped`), so the removals were performed by the scanner's
  reader, and `test_setting_drop_compiled_out.sh` SD-05 is the arm in which a
  scanner removal on the test build changes a scan's result. One re-tracing; it changed nothing.
- **Direction of error**: unchanged. What the tool gets wrong, it gets wrong
  toward "no test notices".

## Step 2: first tests for settings that refuse an action (2026-11-14)

`tests/governance_v4/test_untested_limits.sh` (32 arms) pins 17 settings from
the survivor and broad-only lists, each set against unset with the control
run first. It changes no engine behaviour. Chosen by one rule: the setting
refuses an action, and its default is off, unlimited or weaker.

| Setting | Before | What the arm shows (observed) |
|---|---|---|
| `codegen.max_code_size_bytes` | survives | a longer code string is refused |
| `codegen.max_cumulative_calls` | survives | the call past the cap is refused |
| `codegen.max_cumulative_code_bytes` | broad-only | the call crossing it is refused |
| `limits.execution.call_depth` | survives | HARD block on deeper recursion |
| `languages.per_language.python.max_lines` | survives | HARD block |
| `languages.per_language.javascript.max_lines` | survives | HARD block |
| `restrictions.obfuscation.level` / `.enabled` | broad-only | `hard` is not passed by `--governance-override`; the default (soft) is |
| `restrictions.vcs_secret_extraction.level` / `.enabled` | broad-only | same shape |
| `restrictions.code_injection.block_dynamic_code_gen`, `block_command_injection`, `block_sql_injection_patterns` | survives | false opens its own pattern and no other switch's |
| `exposure_tracking.max_autonomous_actions` | survives | the send past it makes no provider call |
| `exposure_tracking.max_unique_agents` | survives | a second agent is refused at create (A168) |
| `agents.*.tool_result_max_chars` | survives | the model receives the truncated result |
| `agents.*.tool_result_max_total_chars` | broad-only | the result crossing the total is withheld |

**Each of the 17 is live now** (observed on the test build, `007e8dd4`):
with the setting removed as the config loads, its arm fails. The whole-suite
counts above are not re-measured; a full sweep would move these 17 to live.

Probed and NOT given a test at the time, because they refused nothing
(observed; under A2): `limits.code.max_lines_per_block`,
`limits.timeout.per_block`, `languages.per_language.<lang>.timeout`. **They
enforce since 2026-11-14** (the owner's decision: "wire up to enforce and
tighten"), and `tests/governance_v4/test_refusals_enforced.sh` pins them:
with each removed on the test build its arm fails (RE-31, RE-32, RE-41). The
same change made the codegen refusals above, and the `max_unique_agents`
refusal, governance blocks at their configured level (A88, A168); UL-01..03
and UL-11 expect exit 3 now. Not reached for lack of a fixture:
`codegen.max_nesting_depth`, `codegen.max_cumulative_calls_per_agent`,
`exposure_tracking.max_pipeline_depth`.

## Step 3: settings that enforce nothing (2026-11-16)

**The trace.** Candidates came from the three records: the 64 `inert` lines of
`tests/governance_v4/ratchet_classification.txt`, the 74 entries of
`inert_keys_baseline.txt`, and the template baseline's READ BUT INERT group.
The hand-off list was added, for 118 names in all. 86 of them are settings the
shipped template lists. Five of the 86 were missed by the first count, because
the records name a struct field and not the JSON path: `api.tls_cert_path` is
`api.tls_cert`, and `trust_policy.*` is `trust.*`. Every setting was traced
from its loader line to the point of effect, and the ones that could refuse
something were also run.

The probe sets each setting at a value that must trip it. On the same program,
in the same harness, a working setting with the same meaning must refuse. That
control fired in every probe below. Runs are configured (my fixtures, this
container, master `58796deb`); the verified rows are pinned by
`tests/governance_v4/test_no_effect_settings.sh`.

`docs/findings/inert-config-keys.md` (2026-10-03) had traced most of these
already, with the history. This round agrees with it on every key it covers,
with the exceptions noted below.

| Group | Settings | Evidence |
|---|---|---|
| **Live** (the loader or the merge is the consumer; the sweep cannot see it) | `agent_dispatch.default_timeout_seconds`, `meta.inheritance.merge_arrays`, `merge_strategy`, `meta.allow_agent_addition_mid_run` | traced, as the 2026-10-03 write-up found: each agent's `timeout_seconds` reaches libcurl; `mergeRules()`; the reload ratchet |
| **Wired 2026-11-18** (the owner's decision, below; PR 2) | `limits.memory.total_mb`, `limits.timeout.total_polyglot`, `limits.code.max_total_polyglot_lines`, `restrictions.imports.mode` / `allowed`, `languages.per_language.<lang>.imports.mode` / `allowed`, `restrictions.dangerous_calls.blocklist_extra`, `agents.<name>.tool_timeout_seconds`, `trust.require_fresh_signature`, `approval.default_expiry_hours`, `agent_dispatch.max_retries_per_run` (12) | Before: verified (each set to trip, the program ran; its control refused): total_mb 64 vs `runtime.memory_limit` 64 on a 300 MB child allocation; total_polyglot 2 vs `per_block` 1 on 3 s of blocks; max_total_polyglot_lines 4 vs `max_lines_per_block` 2 on 6 lines; an import allowlist naming only `json` vs `blocked: [re]` on `import re`; `blocklist_extra: [sorted]` vs `banned_functions: [sorted]`. Traced, no reader: the tool time limit, the fresh signature, the approval expiry (`--approve` hardcoded 24 h), the retry cap. After: each refuses, beside a control that the same program runs when the setting allows it -- `tests/governance_v4/test_wired_settings.sh` (red on `ec009c5e` for every subject arm) and `test_signature_staleness.sh` ST-06..10; the reload ratchet compares the two new lists (`blocklist_extra`, the import allowlists) |
| **Warned, out of the template and init** (25) | `limits.memory.per_block_mb`, `limits.execution.total_executions`, `limits.data.input_size`, `restrictions.code_injection.block_ldap_injection` / `block_xpath_injection` / `block_template_injection`, `polyglot.parallel.max_parallel_blocks` / `timeout_per_block`, `polyglot.persistent_runtime.max_sessions` / `session_timeout` / `max_memory_per_session_mb`, `polyglot.variable_binding.max_bound_variables`, `polyglot.output.max_output_lines` / `require_json_pipe` / `require_naab_return` / `validate_encoding`, `restrictions.polyglot_output.max_size` / `require_structured` / `validate_json`, `audit.log_events.checks_passed` / `checks_failed`, `audit.provenance.record_decisions` / `record_proof_objects`, `api.tls_cert` / `tls_key` | verified for the injection trio (on and off run alike while SQL concatenation is refused), total_executions (vs `polyglot_blocks`), per_block_mb, timeout_per_block (vs `limits.timeout.per_block`), max_output_lines and max_size (vs `limits.data.output_size`), the three JSON requirements (vs `"polyglot_output": "json"`), and the audit pair (the trail holds no check entry while `polyglot_executed` writes one). Traced for the rest; `api.*` traced to a plain `httplib::Server` (`rest_api.cpp`), so the template's "set tls_cert and tls_key for HTTPS" was false |
| **Moved out quietly** (45) | output formatting (`output.summary.*`, `output.errors.*`, `output.formatting.*`, 13), loader options (`meta.schema_validation.*`, `meta.feature_flags.*`, `meta.environment.*`, 6), `polyglot_optimization` sub-options (9), check sub-options (`max_complexity.max_parameters`, `no_apologetic_language.scan_*`, `no_hardcoded_results.check_return_true_false` / `check_dict_success_fields`), `limits.rate.cooldown_on_limit_ms`, `polyglot.parallel.fail_strategy`, the `requirements.naming_conventions` block, and switches that fail closed (`code_quality.no_secrets.allowlist`, `restrictions.dangerous_calls.allowlist`, `audit.log_events.overrides`, both `tamper_evidence.algorithm`, `trust.check_key_expiry` / `check_revocation`) | traced: no reader outside the loader, the extends merge and the ratchet. The fail-closed ones guard nothing they could loosen: the exact secret listed in `no_secrets.allowlist` still blocks, and revoked or expired trusted keys are always skipped |

**Later (Bundle 19 PR 6, 2026-11-27, the owner's decision 28):** `api.tls_cert` and `api.tls_key` left the warned group: `naab-lang api` serves HTTPS with them and never falls back to plain HTTP, and both are back in the template (`tests/api/test_rest_tls.sh`), so the step-3 group above is two smaller.

**Decided by the owner (2026-11-16):** for the safety-shaped settings, "Mixed".
The ones with a clear meaning and an existing mechanism are made to work. The
rest are taken out of the template and init, and the loader warns "has no
effect" when a config sets one. For the settings that guard nothing: "Move
out, no warning". Built here: the loader's warning (`warnNoEffectSettings()`,
`governance_config.cpp`; one table, ASCII text), and both template copies and
`naab-lang init` no longer writing either group. The 72 loader keys are
recorded in `template_coverage_baseline.txt` under "MOVED OUT" and "WARNED".
The unsigned example configs (hivemind, hivemind_governed, the book's
verification config) lost their warned keys; `examples/agent_harness`'s config
is signed and is left as it is, so it prints two of the warnings.

**Wired (PR 2, 2026-11-18).** The meanings are the record's, and two were
asked: the tool time limit is a governance block like the block time limit
("1 b"), and the import allowlist is static ("2 a": every import a block
writes is listed, a computed import is refused, an allowlist the engine cannot
check refuses the config). `require_fresh_signature` refuses at HARD, whatever
`stale_signature_level` says (the owner's choice, 2026-11-18: "require" means
refuse). The others: the polyglot line total counts each distinct block once;
the polyglot time total interrupts the last block at what is left; `total_mb`
caps the run's memory budget and never raises it; `blocklist_extra` is literal
text, matched as `banned_functions` is; the retry cap is N retries across the
run, then the failing call returns its error; the approval lifetime may be
shortened by `--expiry`, never extended.

**Where this round differs from the 2026-10-03 write-up:**
- It recommended wiring `audit.log_events.checks_failed`,
  `no_apologetic_language.scan_strings` and
  `polyglot_optimization.verification.max_verification_time_ms`. The question
  put to the owner placed them in the warned and quiet groups. That can be
  reopened.
- It also gives `require_fresh_signature` a meaning, which PR 2 took with one
  change: a signature that carries no signing timestamp fails verification at
  HARD (it proposed `stale_signature_level`).

**Found by the trace (A175, open; the owner's call):** the records undercount.
- The template lists 143 keys that the loader never parses at all (screened:
  `python3 tools/template_coverage.py --unread`). 94 of them are mentioned
  nowhere else in `src/`. Spot-checked by hand: 14 of 14 confirmed. Examples
  are `capabilities.network.max_request_size`, the `restrictions.crypto` and
  `privilege_escalation` `block_*` switches, `no_pii.detect_passport` and
  four more of `no_hardcoded_results`'s six `check_*` options.
- The known-keys table accepts them in silence, so neither instrument sees
  them.
- One more parsed key is inert and was missed by the sweep:
  `limits.execution.parallel_blocks`. Its only other reads are a same-named
  field in the dependency analyzer.

## Re-measured 2026-11-13 (first run, before the tool fix)

The scanner and `naab-gov` limits this section describes are closed by the
run above.

Master `09e633e2`, the same three commands as below, 4 jobs. Every count is
**observed** on that run unless it says otherwise. Report only: no engine,
test or template file changed.

| | 2026-10-03 | 2026-11-13 |
|---|---:|---:|
| Units run | 260 | 411 |
| Template settings (enforcement) | 1,474 | 1,534 |
| **live** (a test notices it removed) | 189 (13%) | **310 (20%)** |
| not live | 1,285 | 1,224 |
| Probe runs / time | 940 / 39 min | 1,409 / 45 min |

Of the 189 settings live in October, 182 are still in the template and all
182 are still live. 79 settings moved to live (46 from survives, 33 from
untested), and 49 of the 92 settings added to the template since are live.

**The tool's "untested" count is now 0, and that is an artifact.**
`tests/governance_v4/test_nested_unknown_keys.sh` loads the whole template
(1,775 setting paths), so every setting is "loaded by a suite". The count
that means what "untested" meant in October is the first column below.

### The 1,223 survivors, sorted

| Group | Settings | What it is |
|---|---:|---|
| template-only | 453 | loaded only by the whole-template loader: no suite written for it loads it (October's "untested": 538) |
| inert by trace | 47 | classified `inert` in `tests/governance_v4/ratchet_classification.txt` |
| at the template's value | 414 | every value the probe removed equals the template's value |
| another value | 309 | some suite sets it to a value other than the template's, and none noticed it removed |
| unmeasurable | 1 | `environments.*.quality_gate.enabled`: the removal was requested and never performed |

How far each group can be trusted (all **screened**, none traced per key):

- **at the template's value is not "at its default".** The template writes
  `enabled: true` for checks whose built-in default is off, so removing such
  a key does change the rules; the group says only that no test noticed.
- **another value** says a config some suite loads sets the key to something
  other than the template's value. It does NOT say a suite set the key on
  purpose (corrected 2026-11-13, see "Follow-up checks" below): most of the
  keys checked are loaded only by suites that load a large example config
  and assert on none of them. It can also be a key another key in the same
  removed group masks.
- **inert by trace** covers only keys the ratchet table names; a key outside
  that table can be inert too.
- The ratchet table matched 359 of the survivors (kinds `ratchet`, `order`,
  `fixed`: settings with a security direction): 117 template-only, 122 at
  the template's value, 120 at another value. The 120 are listed in the
  results file (`survivor_group: "other-value"` with a `ratchet_kind`); they
  include `capabilities.network.allowed_ports` (known: A87, binds no program
  connection), the `context_drift.reality_checkpoint.*` keys, 12
  `context_drift.signals.*` switches, the five `exposure_tracking.*` limits
  and the four `hooks.*.timeout` keys.

| Section | Settings | Live | Template-only | Inert | Template value | Other value |
|---|---:|---:|---:|---:|---:|---:|
| scanner | 310 | 0 | 116 | 0 | 106 | 88 |
| code_quality | 228 | 26 | 81 | 1 | 76 | 44 |
| polyglot_optimization | 169 | 2 | 119 | 0 | 39 | 9 |
| context_drift | 120 | 35 | 34 | 0 | 10 | 41 |
| restrictions | 80 | 18 | 0 | 6 | 40 | 16 |
| languages | 74 | 6 | 0 | 3 | 53 | 12 |
| agents | 54 | 30 | 11 | 0 | 3 | 10 |
| capabilities | 43 | 21 | 9 | 0 | 10 | 3 |
| circuit_breaker | 39 | 28 | 3 | 0 | 2 | 6 |
| contracts | 32 | 8 | 17 | 0 | 0 | 7 |
| output | 29 | 2 | 1 | 13 | 11 | 2 |
| audit | 28 | 12 | 1 | 6 | 6 | 3 |
| requirements | 26 | 3 | 7 | 0 | 8 | 8 |
| limits | 22 | 10 | 0 | 0 | 3 | 9 |
| polyglot | 22 | 1 | 0 | 11 | 5 | 5 |
| governance | 21 | 6 | 11 | 0 | 1 | 3 |
| 38 smaller sections | 237 | 102 | 43 | 7 | 41 | 43 |

### Controls and limits of this run

- **Positive control: PASS.** The eight settings the first run named as
  load-bearing are all live again, each noticed by a named suite
  (`capabilities.shell.enabled`, `mode`, `capabilities.network.enabled`,
  `circuit_breaker.enabled`, `context_drift.enabled`,
  `agents.*.shell_allowed`, `capabilities.filesystem.blocked_paths`,
  `meta.inheritance.merge_arrays`).
- **No flaky suites**: no unit's two baselines disagreed.
- **scanner: 310 settings UNMEASURABLE by this tool, in both runs** (traced
  2026-11-13). `ScannerEngine::loadConfigFromPath()` (`src/scanner/scanner.cpp`)
  opens govern.json and reads its `scanner` section itself; it never passes
  through `loadFromJson()`, where the removal hook lives. A requested removal
  is performed and logged by the governance loader in the same process, so
  the tool counts it as done, while the scanner still reads the key. The
  scanner's rows in the tables above (and in October's) are not evidence
  either way; without them, 310 of 1,224 measurable settings are live (25%)
  and 913 survive.
- **Only `naab-lang` carries the hook.** A setting a suite checks through
  `naab-gov` (lint, check, diff, ratchet, taint) is loaded by a binary that
  cannot remove it, so it reads as a survivor. This is the
  false-"no test notices" direction, and it has grown since October with the
  `naab-gov` suites.
- The first run's limits (below) still apply: single `.naab` tests are not
  covered, and group removal can mask.
- The probe was run twice: a container restart stopped the first at suite
  323 of 328, with 308 live at that point.
- **Adversarial pass.** The claim judged most likely wrong was "the scanner
  section has no live setting". Looking for the scanner's reader showed the
  instrument does not reach it (above), so the claim was withdrawn rather
  than confirmed. One re-tracing; it changed the reading of 310 rows. Not
  re-traced: the per-key sorting, which is screened.
- **Direction of error.** Everything this tool can get wrong, it gets wrong
  toward "no test notices" (the scanner, `naab-gov`, masking). A setting it
  calls live was noticed by a named suite on a real run.

### Follow-up checks (2026-11-13, after the first write-up)

Made to answer what to do with the survivors. Each is **observed** unless
it says traced or undetermined; master `09e633e2`.

**The first write-up was wrong about the "another value" group.** It called
the group "the strongest lead that a test is missing: a suite bothered to
set the key". Of the 120 with a security direction, the 47 under
`capabilities`, `exposure_tracking`, `hooks`, `agents`, `codegen`, `trust`,
`governance`, `restrictions`, `languages`, `audit` and `agent_dispatch`
were listed with the suites that load them. Most are loaded only by suites
that load a whole example config and assert on none of these keys:
`test_agent_harness_example.sh`, `test_init_governance.sh`,
`test_readme_claims.sh`, `test_govern_json_fuzz.sh` and
`test_protection_map.sh`. Those keys are untested, not "tested and
unnoticed". The other 73 of the 120 were not listed.

The three groups the first write-up named:

- **`hooks.*.timeout`: no test gap.** `test_hooks.sh` sets 1 or 3 seconds;
  the default is 5 (`HookConfig::timeout`, `governance.h`, traced). With the
  key removed a hook that sleeps 60 seconds is still stopped, so the
  verdict cannot change and nothing loosens.
- **`capabilities.network.allowed_ports`: no test gap.** It binds no
  program connection (A87).
- **`exposure_tracking.*`: a real lead.** Every limit defaults to 0, which
  is unlimited (`ExposureTrackingConfig`, traced), so removal loosens.
  `tests/governance_v4/depth/test_depth_runtime.sh` loads them and did not
  notice. **Undetermined** why; the observation that would settle it is
  that suite run with one of these keys removed alone, which rules out
  masking by the rest of its group.

**Inert keys in the template: 54, not 47.** The 47 above is what the first
matcher found among the survivors. Matching the ratchet table's `inert`
lines against every template setting, with the lines that cover a whole
block, gives 54: 53 survive and 1 reads live
(`requirements.naming_conventions.enabled`, noticed by
`test_nested_unknown_keys.sh`; why is undetermined, the suite's text does
not name the key). Of the 54 lines, 18 give a trace as their reason and 36
a grep ("screened"). Finding 1 below is a grep-built inert list that held
live settings, so the 36 are leads until each is traced to its point of
effect and tried set against unset.

**The secrets macro pattern on ordinary C and C++** (A148(a), #374). The
pattern was run, as a Python regular expression with the same text and
case-insensitivity, over the C and C++ sources on this machine that hold
no credentials: `/usr/include` (3,996 files), the repository's `src/`,
`include/` and `external/` (2,203 files), 4,155 string-valued `#define`
lines in all.

| | Count |
|---|---:|
| Lines the pattern flags | 5 |
| Files they are in | 1 (`openssl/obj_mac.h`) |
| Of them, a credential | 0 |
| All-capitals names ending in a credential word (`ERR_BAD_TOKEN`) | 0 |

The five are object names (`LN_userPassword "userPassword"` and four like
it), matched because the pattern table is case-insensitive. A block is
checked by its own text, never by a header it includes, so they matter
only pasted into a block. What this does not measure: application code,
where a macro such as `ERR_BAD_TOKEN "bad_token"` would be flagged
(verified in #374) and was simply not present in these sources.
`code_quality.no_secrets.allowlist` is one of the inert keys, so the remedy
for a false alarm is renaming the macro.

## How it is measured

`loadFromJson()` in `src/runtime/governance_config.cpp` is the one function
every config load passes through: file, `extends` chain, inline string, mid-run
reload. A **test build only** (`cmake -DNAAB_CONFIG_MUTATION=ON`) reads three
variables there:

| Variable | Effect |
|---|---|
| `NAAB_SETTINGS_LOG` | append every setting path the loaded config contains |
| `NAAB_DROP_SETTING` | comma-separated paths to remove before parsing (`*` matches any key at that level) |
| `NAAB_DROP_LOG` | append each drop actually performed, with the value dropped |

In a normal build none of this code exists. An environment variable that can
delete a governance setting would be a bypass, so
`tests/security/test_setting_drop_compiled_out.sh` checks the shipped build:
the variable's name is not in the binary, and a requested drop of
`capabilities.filesystem.blocked_paths` leaves the path blocked. Pointed at a
test build, both arms fail, which is the proof the check can fail. (The
subject is a `file.read`, decided in the standard library; a `<<sh>>` block
cannot run on build-windows at all.)

`tools/testrunner/setting_drop.py` drives it:

1. **map**: runs every shell suite twice on the test build, logging what each
   one's configs really contain. This produces a measured map of suite to
   settings, and a baseline verdict (exit status and skip-marker count) for
   each suite. A suite whose two baselines disagree is excluded as flaky.
2. **probe**: for each suite, drops groups of up to 32 of the settings it
   loads, and bisects any group whose drop changes the verdict, down to
   single settings.
3. **report**: classifies every template setting.

```bash
cmake -S . -B build-mut -DCMAKE_BUILD_TYPE=Release -DNAAB_CONFIG_MUTATION=ON
cmake --build build-mut --target naab-lang naab-gov -j4
python3 tools/testrunner/setting_drop.py map   --mut-binary build-mut/naab-lang --jobs 4
python3 tools/testrunner/setting_drop.py probe --mut-binary build-mut/naab-lang --jobs 4
python3 tools/testrunner/setting_drop.py probe --resume --mut-binary build-mut/naab-lang --jobs 4   # after a stopped sweep
python3 tools/testrunner/setting_drop.py probe --settings a.b,c.d --mut-binary build-mut/naab-lang  # named settings alone
python3 tools/testrunner/setting_drop.py report
```

Since #378 the hook is `include/naab/testing/config_mutation.h`, called by
`loadFromJson()` and by the scanner's own reader, and `naab-gov` is built
with it (see the top section).

`map` took 15 min and `probe` 39 min (940 runs) on 4 cores.

## Results

| Status | Settings | Meaning |
|---|---:|---|
| **live** | **189** | dropping it changed some test's verdict |
| survives | 747 | tests load it, none noticed it dropped |
| untested | 538 | no test loads it at all |
| documentation | 19 | `rationale` / `description`: read into reports, not enforcement |

Of 1,474 enforcement settings, **189 (13%) have a test that would notice if
they broke**.

**survives is a list to triage, not a verdict that a setting is dead.** A
surviving setting is one of three things:
- dead: it does nothing;
- set to its default: the drop changes nothing by design (a sweep over
  explicit values cannot see a default);
- untested: it works, but no test checks its effect.

The JSON records which suites load each setting, as the starting point for
telling these apart.

| Section | Settings | Untested | Live | Survives |
|---|---:|---:|---:|---:|
| scanner | 310 | 116 | 0 | 194 |
| code_quality | 219 | 75 | 19 | 125 |
| polyglot_optimization | 169 | 120 | 0 | 49 |
| context_drift | 98 | 24 | 24 | 50 |
| restrictions | 79 | 23 | 11 | 45 |
| languages | 74 | 48 | 5 | 21 |
| agents | 47 | 11 | 23 | 13 |
| capabilities | 43 | 9 | 20 | 14 |
| contracts | 30 | 20 | 2 | 8 |
| requirements | 30 | 7 | 0 | 23 |
| output | 29 | 3 | 0 | 26 |
| audit | 28 | 2 | 6 | 20 |
| circuit_breaker | 25 | 3 | 14 | 8 |
| limits | 24 | 0 | 9 | 15 |
| agent_review / scorers / orchestra / environments / governance_baseline | 31 | 31 | 0 | 0 |

## Controls

- **Positive control.** The settings known to be load-bearing all come out
  live, each noticed by a named suite:
  - `capabilities.shell.enabled` by `test_sandbox_engine_parity.sh`;
  - `mode` by `test_r13_fixes.sh`;
  - `capabilities.network.enabled` by `test_governance_validity.sh`;
  - `circuit_breaker.enabled` by `test_cb_masked_child.sh`;
  - `context_drift.enabled` by `test_bsd_cdd_gate.sh`;
  - `agents.*.shell_allowed` by `test_shell_content_split.sh`;
  - `capabilities.filesystem.blocked_paths` by `test_governance_authority.sh`.
- **No unmeasurable drops.** Every drop the probe requested was performed and
  logged by the engine itself.
- **No flaky suites.** No suite's two baselines disagreed. A first run showed
  one; that was the harness's own fault, below.

## Findings

### 1. `inert_keys_baseline.txt` lists live settings

`meta.inheritance.merge_arrays` is in the inert baseline, yet the probe found
it live, and the result reproduces.
- **Without the drop**, `tests/governance_v4/test_extends.sh` passes 44/44,
  twice.
- **With it dropped**, the suite fails 5, identically both times, including
  T18a ("SECRET_A blocked (from parent)") and T18d ("SECRET_A value not
  leaked").
- **What breaks:** array inheritance, so a parent config's blocked
  environment variable is lost.

**Root cause.** `test_inert_key_sweep.sh` searches for readers in every
source file *except* `src/runtime/governance_config.cpp`, to avoid counting
the parser as a reader. But that file also holds real consumers: the
`extends` merge logic, ratchet decisions and the telemetry forwarder's setup.
This contradicts the sweep's own claim that it "can only UNDER-report".

Probably live by the same mechanism (a consumer inside that file that is not
a parse line, clamp, ratchet compare or merge copy):
- `meta.inheritance.merge_strategy`;
- `agent_dispatch.default_timeout_seconds`;
- `meta.allow_agent_addition_mid_run`;
- six `telemetry_output.forward_*` / `webhook_auth_header` keys.

**Not changed here.** Removing any of these from the template as "inert" would
remove working features.

### 2. The template is missing settings that work

315 setting paths that suites load are not in `govern-template.json`.
- **260 are real settings the loader reads**, for example:
  - `agents.*.api_base`;
  - all of `circuit_breaker.output_admissibility.*`;
  - `circuit_breaker.deescalate_sustained`;
  - the newer `context_drift.signals.*`;
  - `telemetry.decision_snapshots`.
- The rest are deliberate fixtures (misspellings that test the unknown-key
  warning) or entries in maps where the user chooses the names.

### 3. Tests that set keys the engine ignores (fixed)

The first version of this table named the suite that LOADED each key. Several
keys were not in those suites at all: they sat in a config file a suite's
programs discover by walking up from their own directory. The table below
names the file, and every row has since been fixed.

| Key | Why it does nothing | Where it was | Fix |
|---|---|---|---|
| `taint_sources`, `sinks` (top level), `mode: "HARD"` | Wrong location (`taint_tracking.sources` / `sinks`) and an invalid mode | `test_container_taint_vm003.sh`, `test_taint_polyglot_vm001.sh` | Rewritten to `taint_tracking.*`; exact arms now prove taint decides |
| `capabilities.process.allow_spawn` (and the rest of that block) | Nothing under `capabilities.process` is read (A16; `allowed_commands` and `spawn` included) | `test_drift_detection.sh` T51, `test_bsd_cdd_fixes.sh` | Removed |
| `capabilities.env_access` | Not a key | `tests/robustness/govern.json` (loaded via `run_differential.sh`) | Removed |
| `limits.code.max_functions` | Deliberately removed (it duplicated a scanner check) | `tests/robustness/govern.json`; `tools/agent-governance/govern.json` (loaded via `test_multiagent_governance.sh`) | Removed |
| `meta.require_signature` | Deliberately removed (V-SC-008) | `examples/hivemind_governed/src/govern.json` | Removed |
| `restrictions.max_string_length` | Not read anywhere: `max_string_length` is a struct field nothing parses or reads (`governance.h`). The earlier "only `languages.python`" was wrong | same | Removed |
| `scanner.code_quality.complex_boolean_expr.max_operators` | Not read; the scanner reads `max_conditions` | `tools/agent-governance/govern.json` | Removed |

Every fix is a deletion, never a rename to the real key. That was deliberate:
a dead key changes nothing, so deleting it changes nothing (the five affected
suites produced identical output before and after), while a rename can
LOOSEN. `max_operators: 4` renamed to `max_conditions: 4` would raise the
scanner's limit above the default of 3 that is in force today. Where an intent
to restrict had no real key to land on (`env_access`, `max_string_length`),
inventing enforcement in a test fixture is not the fix either.

Checked and NOT a defect: the shorthand forms some older configs use. The
loader accepts top-level `sandbox_level`, `capabilities.network` as a
boolean, `capabilities.filesystem` as a string and `capabilities.shell` as a
boolean (`governance_config.cpp`, the legacy block before the object forms),
and each feeds a field the engine enforces (`network_allowed`,
`filesystem_mode`, `shell_allowed`, `sandbox_level_config`).
`capabilities.env_vars.read` is a real HARD master switch. Measured, not just
traced: with `test_bsd_cdd_fixes.sh`'s shorthand config, `"network": false`
turns an `http.get` into a governance HARD block (exit 3, citing
`capabilities.network`); without it the call is refused at a different layer
(exit 1). An earlier draft of this section listed these as wrong-type values
that do nothing -- that was an assumption about the type, made without
reading which forms the loader accepts.

The two taint tests had failed against the dead interpreter, but that did not
mean they tested taint. Taint tracking is off by default, and enforce mode
upgrades the sandbox to `standard`, which refuses `env.get` itself. Their
broad greps ("denied", "governance") matched that sandbox refusal, so taint
tracking was never reached: an outer gate masking the inner one.

## Limits

- **Single `.naab` test files are not covered.** The naab phase's own
  `govern.json` files are not covered, so "untested" may be slightly high.
- **Masking.** Group bisection can in principle miss a setting whose effect
  another setting in the same group masks. That shows as "survives", which is
  why survivors are triage material rather than a verdict.
- **Per-agent and per-function settings are grouped by field name.**
  `agents.reviewer.model` and `agents.planner.model` are both counted as
  `agents.*.model`.
- **Two harness defects were found and fixed during the measurement:**
  - the build check's own `govern.json` sat in a parent directory of every
    suite, and 35 suites discovered it;
  - SKIP markers in coloured output went uncounted (#276).

  The results above are from the corrected runs.
