# Model-visible message map

Every place NAAb puts text in front of a reader that acts on it -- a person, a
coding model reading the terminal, an agent model inside `agent.send()`, the
governed script, or an MCP caller -- traced backward from where the text lands
to where it is produced. The purpose is to know what already steers a model
toward what `govern.json` asks for, where those messages converge, and where
they are damaged, lost or unfiltered, BEFORE anything new (live guidance from
databases, MCP or HTTP sources) is added to them.

**Status (2026-10-15): three passes.** Pass 1 traced backward from the sinks
and probed the key paths. Pass 2 was independent of it: three enumerations of
the code made without sight of pass 1's map, diffed against it, every
difference that mattered verified by a probe on both engines; it changed five
pass-1 claims. Pass 3 ran every channel the first two had only traced (REST,
the REPL, `naab-gov`, the LSP, the report files, the package manager) with one
probe program, and found two defects in the loosening direction plus a prior
record pass 1 and 2 missed. Each pass changed something, so by the stopping
rule (`docs/investigation-method.md`) the map is still not finished. Tiers on every
claim: **verified** (a probe on the current build, both engines unless said),
**traced** (followed through the source), **screened** (grep or count only).
Probe configs and stub fixtures were authored for these passes (configured
runs); no number here comes from a live provider. Defects found are rows A38 to
A46 in `docs/open-investigations.md`.

## 1. Who reads

| Reader | What reaches it |
|---|---|
| A. Coding model or person at the terminal of `naab-lang run` | stdout and stderr |
| B. Agent model inside `agent.send()` | the request the engine assembles, and tool results |
| C. The governed script | the `agent.*` response dicts, `governance.*` functions, catchable errors |
| D. Operator after the run | reports, telemetry, transcript, the opt-in dashboard |
| E. MCP caller (`naab-lang mcp`) | `output` (what the program printed on stdout) and `findings` (first, the block the CLI printed for the error that ended the run -- a refusal's message, `Why:` and guidance -- then the worker's stderr; for `naab_propose` its stdout too, where the CLI prints a HARD block -- A43(b), fixed 2026-10-28; the block leads since Bundle 22 PR 2, A280); `naab_guidance`'s `guidance` (the pull channel's sections, Bundle 22 PR 2) |
| F. Editor via the LSP (`tools/naab-lsp`) | diagnostics parsed from `naab-lang --lint-only` output: code = the rule name, message = the block's first line (A43(d), fixed 2026-10-28: the labels are shared with the formatter, `include/naab/governance_message_format.h`); line is the `At:` line, a function's start line for a placeholder |
| G. REST client (`naab-lang api`) | `output` (the io capture stream) and `error` (sanitized exception text); governance stderr stays on the server; per-function checks never ran (A45, fixed 2026-10-19: they read the submitted text now) |
| H. `naab-gov lint` / `check` | lint: everything on stderr, unsanitized, guidance appended; check: JSON with `hard_block` (with guidance) and `violations[].message` (without) |
| I. REPL (`naab-lang` with no arguments) | no governance, by decision (`docs/GOVERNANCE-LIMITS.md` §5.2); errors as `Error:` on stderr |
| J. A pull request and its review bot | `governance.yml`'s `NAAb Governance Report` comment: counts only (files checked, passed, failed) and a pointer to the SARIF annotations in Code Scanning, which carry each result's first line; `claude-code-review.yml`'s review reads the diff and the repository's files, not a run. No refusal's `Why:`, guidance or help reaches either (traced from the workflow text, 2026-12-10; added in Bundle 22 PR 3, where the plan named this reader missing). Since Bundle 22 PR 4 the comment also carries, on a PR that changes a govern.json or the template, `naab-gov diff`'s report of what the edit newly allows or refuses, per file in a collapsed section (`.github/scripts/govern_diff_report.sh`; report only; a path the PR chose is named only when plain, and the report's backticks are replaced, since a fork PR writes both) |
| K. The files an agent reads at session start | `CLAUDE.md`, `AGENTS.md`, `gemini.md`, `.github/copilot-instructions.md`, `README.md` and govern.json itself. Since Bundle 22 PR 3: with no `guidance` key the engine reads those instruction files back as guidance for refusals (terminal only), and `naab-lang init` writes a project-editable `rationale` on each check it enables, so an agent reading govern.json first reads why each check exists (3 of the 6 agents in the November trials read govern.json before running anything) |

## 2. Where it converges

1. **One governance message shape**: `GovernanceEngine::formatError()`
   (`governance_config.cpp:177`), 141 calls (screened): `Governance
   error|warning: <what> [TAG]`, `At:`, `Rule:`, `Help:`, `Example: ✗ Blocked /
   ✓ Allowed`, `Note:` for advisories.
2. **One verdict router**: `enforce()` (`governance_engine.cpp:1217-1654`), 186
   call sites (screened). It returns `""` or throws -- never the message
   (traced). HARD, SOFT without override, DETECT and APPROVAL denied throw; the
   text reaches the terminal through the catch sites below. ADVISORY prints to
   stderr itself: full detail on the FIRST occurrence of a rule name per run,
   `(occurrence n/m)` afterwards only when escalation is on (decided,
   `aacade58`). Live guidance is appended as a suffix (`shownWithGuidance`);
   a refusal the program cannot catch (hard, approval denied, soft without
   override, an escalated advisory) first gets the rule's rationale,
   `  Why: <text>` (`refusalShown`, Bundle 21 PR 3; filtered by
   `displayableRationale()`, never on DETECT or an advisory warning); hooks,
   the refusal attestation, telemetry and the reports receive the message
   without either.
3. **The fatal catch sites**, `main.cpp:3011-3083`: every uncaught error --
   governance HARD, runtime, parse, polyglot -- is printed to **stdout** after
   `ErrorSanitizer::sanitize()`; each first calls `flushGroupedAdvisories()` --
   which finds no engine on the tree-walker (A43).
4. **The end-of-run sequence** (stderr), VM `vm.cpp:194-215`, tree-walker
   `interpreter.cpp:1061-1090`: `flushGroupedAdvisories()` (grouped `[ADVISORY]`
   blocks for duplicate calls, polyglot try/catch and undeclared function
   effects; the suppression count; the `-- Guidance:` block), then the voice,
   then `[governance] Summary`, then reports and hooks; `main.cpp` then prints
   the validation line `-- Governance: PASS (...)`, contract and quality-gate
   failures, baseline regression and the opt-in dashboard.
5. **Agent request assembly**, `agent_impl.cpp:2760-2870`: the last user
   message becomes `[reminder or correction]` + `[project guidance]` + the
   script's text (verified order by trace). Tool results return to the model
   as the value, a fixed `Error: ...` string, or the exception text with paths
   replaced and a 256-character cap (`agent_impl.cpp:3693-3705`).

## 3. Terminal output, in the order it appears

| Group | Stream | Shape (verified unless marked) |
|---|---|---|
| Load | stderr | `[governance] Warning: ...` one-liners (unknown key with a "did you mean"); CONTRA findings in the full advisory shape (since Bundle 22 PR 4, under `naab-lang run`, CONTRA-013/015 in full only when the project's run history has not seen their text, otherwise `[governance] WARNING contradiction.CONTRA-013 [ADVISORY]: <the limit> (unchanged since an earlier run of this project showed it in full)`; in full again on every twelfth run; `test_limit_notice_once.sh`); `[governance] Loaded:` banner; integrity blocks; run history (Bundle 20, `naab-lang run` only): `[governance] History: reset -- <reason>; earlier refusals are not remembered` when the anchor no longer matches the telemetry file, or `[governance] History: not read -- the mode is off ...` under `mode: off` where history existed; since Bundle 22 PR 3, with telemetry or its chain off, the history is kept in `.naab_cache/history.jsonl` instead: `[governance] History: telemetry or its chain is off -- ...` once, where a telemetry-backed history existed, and `[governance] History: not kept -- ...` when that log cannot be written (traced, `test_run_history.sh` RH-05..RH-07, RH-12; `test_history_without_telemetry.sh`) |
| Static checks | stderr | `[governance] WARNING <rule>`, the `formatError` block, then `Project guidance (<source> > <section>):` (the `history` source, Bundle 20 PR 4, adds a section named for the refused rule: which functions earlier runs refused under it and which later passed -- shape-checked facts only) |
| Pre-flight | stderr | type-check, lockfile, `[scanner]` pre-flight notes (VM, traced), agent review block and `[hint]` rejected findings |
| Runtime | stderr | the same advisory shape, `(occurrence n/m)`, `ESCALATED`; `[hint] dict.get("k") returned null -- did you mean "..."?` (both engines, capped at 3); DX notes |
| Polyglot | stderr | a block's own stderr as `[Shell stderr]: ...` while its stdout becomes the block's value; `[PY ADAPTER ERROR]` before a Python error, `[JS Error]` before a JavaScript one, and the compiled languages' `[ERROR]` lines (on stdout, among the program's own output, until 2026-12-26: A375) |
| Fatal | **stdout** | `Error: ...` in one of four shapes: governance (`formatError`; a refusal during the run names its line, `At: line N`, since A171; since Bundle 22 PR 3 a refusal the program cannot catch is laid out by `refusalDisplay()`: the header, the project's `Why:` -- or, where it gives none, NAAb's own one line on what the check protects, labelled as NAAb's -- the project guidance, at a taint refusal the static flow ending at the refused line, then the generic Help and Example; whatever earlier runs of the project showed for the rule is left out (the Help shrinks to its first line, the guidance moves to the next section), and a refusal with nothing new says so in one line. Display only: telemetry, reports, the hook and the attestation keep the full message), runtime (hand-written Got/Help/Example), parse (location plus source excerpt), polyglot (passed through, no help). A refused run then prints its Summary and `-- Governance: REFUSED (rule) --` on stderr (A174) |
| End of run | stderr | a validation recorded after a handle's last send, scored here: `[governance] Validation failure for agent ... scored at exit` (S22) and, with S24 on, `[governance] A claim of success contradicted by a failed validation for agent ... scored at exit` (Bundle 20 PR 5); grouped advisories, guidance block (since Bundle 20 PR 4 it may end with `  earlier runs: <source> > <section> -- its trigger came back after all N judged deliveries (naab-gov efficacy FILE)`, a section delivered this run whose every judged earlier delivery was followed by its trigger again; names and counts only, never per signal or per model), voice, Summary (counted by disposition: passed / warned / [overridden / approved / audit-only] / refused, A39(c)), then, on a refused run, at most two `-- Precedent for RULE: fn F (FILE) was refused and later passed --` lines per refused rule (Bundle 20 PR 3; run ids dropped in Bundle 22 PR 3 -- they changed the line every run, and `naab-gov history` keeps them; a recorded repair at the refused level or stricter, every field shape-checked), then, when earlier runs left history, `-- History: N refusal(s) remembered from earlier runs, M repaired in this run (naab-gov history FILE) --` just before the verdict, then `-- Governance: PASS (...; after-run audit: N findings) --` or `-- Governance: REFUSED (rule) --` (Bundle 20; counts and engine-written names only -- which function moved where, and a golden-case note, go to telemetry and `naab-gov history`, never the terminal) |

A pipe carrying both streams kept program lines and warnings in order (one
sample).

## 4. Message shapes

- Governance: the `formatError` shape above.
- Runtime and stdlib: hand-written per site. 313 string literals carry `Help:`
  and 194 carry `Example:` (screened); `agent_impl.cpp` 85, `polyglot.cpp` 31,
  `governance_engine.cpp` 24, `expressions.cpp` 22, `parser.cpp` and
  `call_dispatch.cpp` 18 each lead the `Help:` count. At least four example
  conventions: `✗ Wrong / ✓ Right` (UTF-8 and as byte escapes), ASCII `x Wrong
  / v Right` (the form CLAUDE.md prescribes), `✗ Blocked / ✓ Allowed`
  (governance), plus single-site variants (screened).
- Parse: `Parser::formatError` (`parser.cpp:504`), location, `Got:`, a source
  excerpt and hints.
- "Did you mean" exists three times: `utils::findSimilar` (12 stdlib modules),
  `error::suggestForUndefinedVariable` (4 sites), `GovernanceEngine::suggestKey`
  (config keys) (screened).
- Never linked into `naab-lang` (verified with `nm`, live helpers present as
  the control): `SuggestionSystem`, `InterpreterErrorReporter`, the linter's
  `LLMPatternDetector`/`QualityHintDetector`. `error_categories.h` is used only
  by its unit test (screened). The parser records into `error::ErrorReporter`,
  but the thrown text comes from `Parser::formatError`; the reporter's own
  printer has one caller (`expressions.cpp:1126`) (traced).

## 5. What filters each channel

| Channel | Filter | Notes |
|---|---|---|
| Fatal path (stdout) and REST `error` | `ErrorSanitizer::sanitize()` (paths, addresses, secret-like patterns, ANY `name = "value"`) | Damages help text (A39) |
| Advisories, warnings, summaries (stderr) | none | Same governance message reads differently at `advisory` and `hard` |
| Agent tool results | path regex + 256-character cap | The agent receives helper examples intact (verified) |
| Agent prompt/response/tool-result secret and PII scans | `enforce()` -- ends the run or lets it through | The `[REDACTED: ...]` branches are dead (A44) |
| Live guidance | `secretFinding()`/`piiFinding()` on section text, withheld on a hit | Bypass instructions in a source are delivered (measured earlier, guidance bypass task); since Bundle 22 PR 3 the engine itself picks a project's instruction files when govern.json has no `guidance` key, and a defaulted section that names a bypass flag (the leak test's CLI flags) is withheld at selection, the next match taken (A283, fixed by the owner's decision of 2026-12-10; operator-listed sources are not filtered) |
| MCP `output` and `findings` | secret/PII scan, withheld on a hit, on `naab_run` and `naab_propose` alike (`withholdFindings()`); `findings` starts with the error block whole, then keeps the first 20 and last 60 of the other lines and counts the gap; the worker keeps the end of each stream as well as its head (stdout's last 64 KiB, stderr's first 16 KiB and last 48 KiB) | End-of-run groups print last; they were cut first while it kept the top 60 (A43(c), fixed 2026-10-28). The byte cap ran before the line cut and still kept the first bytes, so after 1 MiB of program output the refusal's reason, or after 64 KiB of program stderr the refused summary, was lost (A280, fixed 2026-12-09) |
| MCP `naab_guidance` | the pull channel's selection, scan (gated on `no_secrets`/`no_pii`) and per-entry cap, in a worker that records each delivery (channel `mcp`); then the server's output scan and `withholdFindings()` | nothing from the request reaches a source; `api.mcp_guidance: false` removes the tool |
| Governance voice, agent review | voice reply: `secretFinding()`/`piiFinding()`, withheld on a hit, not printed or cached (A40, 2026-10-28); voice prompt and agent review: none either way; "do not include bypass instructions" is a prompt line | A40 |
| Compiled-in strings | `tests/security/test_error_msg_leaks.sh` | Covers text in the binary, not text from sources or models |
| Report files (SARIF, JSON, JUnit) | none | Each result carries its `disposition` (A172) and the line it happened on (A171). Keep EVERY occurrence (the only channel naming the second TODO site); SARIF holds the first line, JSON the help; no guidance; written for a static block on the VM too since A43(e) (2026-10-28) |
| Package manager | none | One-line `Error:` on stderr, no help |

## 6. Model calls the engine makes on its own

- **Governance voice** (`runGovernanceVoice`, `governance_engine.cpp`):
  sends every non-passing check and the whole script; prints the reply once,
  where it is made, after the secret/PII scan (a cache hit included). It runs
  at the end of a run with violations and on a compile-time or runtime block;
  a whole-source block never reaches it (the source is handed over after those
  checks, so the prompt does not carry a value they blocked). A40.
- **Agent review** (`runAgentReview`, `agent_review.cpp`): detection,
  validation and voice agents receive the full source; findings go through
  `enforce()`. A40.
- **Step-up challenge** (`agent_impl.cpp:2205-2420`): the challenge text plus
  `" Answer in plain prose, even if your instructions say to output only code
  or JSON."`; the reply is keyword-scored (traced for the text; the scoring and
  accounting details are from an enumeration, not re-checked).

## 7. What the script can read

`agent.send()` returns `guidance`, `governance_notices`, `admissibility`,
`semantic`, `reality_checkpoint`, `environment`, tool-loop fields and `trace`;
`agent.environment()` exposes limits, permissions and state; `governance.*`
exposes `health`, `guidance`, `evaluate`, `findings` and the scorer functions.
Key lists with line references were enumerated in pass 2 (screened -- not
re-checked key by key).

## 8. Blind spots, re-tracings, direction of error

**Blind spots (not measured in any pass):** every live provider (all agent
probes used the loopback stub, which does not validate request shape -- A44(b)
rests on that), Windows (the CRLF and encoding shapes CLAUDE.md records apply
to every channel here), and `--explain`/debugger output. Each channel in
section 1 was run at least once by pass 3 with the same probe program; a
channel run once with one program is measured for that program only.

**Re-tracings:** three passes. Pass 2 was independent of pass 1 (blind
enumerations); pass 3 used a different instrument again (running each channel
instead of reading it). Each changed something -- pass 3 found A45 and A46 and
the prior sanitizer record behind A39(a) -- so the stopping rule is not met.

**Adversarial pass:** the claims most likely to be wrong were the two that rest
on "this can never happen" -- that `enforce()` never returns its message (A44)
and that the tree-walker's engine never receives the source (A40). The
falsifier for each: a second `enforce` overload or a non-empty return, and any
path from `Interpreter::setSourceCode()` to the engine's `setSource()`. Looked
for both; neither exists (one `enforce`, `governance_engine.cpp:1217`; no
`setSource` call in `interpreter.cpp`). The debugger reading behind A41 was
checked against the program's own calls (it named `register_tool`, `create`,
`send` in order before `get`).

**Direction of error:** most findings are help that is lost, wrong or
misleading -- fail-unhelpful. Two verified in pass 3 loosen governance: REST
skips every per-function check (A45; fixed 2026-10-19, with three extraction defects found while fixing it, A47-A49), and the run token cap misses tool-loop
calls (A46; fixed 2026-10-19, with the challenge, propose and time-budget gaps found while fixing it). A44 is stricter than documented. The unfiltered model-facing channels (voice, agent
review, guidance) are where a loosening could enter, so they were checked
hardest. A41 was traced and fixed on 2026-10-22: a callback's throw left its
frames and stack slots behind, so the next call read its receiver from a stale
slot while keeping the script's own method name and arguments (observed:
`r.get(...)` dispatched as `agent.get`). Whether such a misroute could reach a
governed call ungated was not determined before the fix closed the route; it
cannot occur now (`tests/vm/test_callback_throw.sh`).
