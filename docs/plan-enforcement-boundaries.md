# Plan: one policy, two enforcement mechanisms

Status: stages 1 and 2 landed in #223, stage 3 in #224. Stage 4: the reporting
half landed with them; the enforcement half was deliberately not built while
Landlock could not run here (the reason is recorded below), and is built for
child processes in Bundle 24 PR 3 (2026-12-04, `docs/plan-os-confinement.md`).

This plan exists because four separately-reported findings turned out to be one
defect wearing four coats, and patching them individually would have left the
shape that produced them intact.

## The defect

Enforcement is written at call sites rather than at boundaries, so its coverage
equals whoever remembered to type it. Every finding traced in this campaign is
that sentence with different nouns:

- the sandbox capability check written sixteen times in sixteen executors, most
  of the copies wrong (F41, fixed in #222)
- the sandbox installed by the command line and not by the other entry points
  (F29, fixed in #223)
- `govern.json` protected from NAAb programs but not from the package manager
  (F39, fixed in #221)
- the audit-log signature check conditioned on the entry carrying a signature
  (F31, fixed in #218)

Underneath all of them, absence of context means permission. No sandbox
installed reads as nothing to check. Forgetting and allowing are the same code
path, so a gap never announces itself.

## What was measured

Provenance matters here, so each row says how it was established. "Measured"
means a probe was run and its effect observed; "traced" means read in the source
and not executed; "unmeasurable" means the probe could not be made to run and
the question is open.

| fact | how |
|---|---|
| Of seven entry points constructing an `Interpreter`, two install a `ScopedSandbox` (`main.cpp`, `context.cpp`); four REPL sources and `rest_api.cpp` install none | traced |
| The one `ScopedSandbox` in `main.cpp` (line 1369) sits INSIDE the `if (command == "run")` branch opened at line 1105; `calibrate` (4042) and `race` (4394) are sibling branches outside its scope | traced |
| A Rust block posted to `/api/v1/execute` under `sandbox_level: "restricted"` EXECUTES and writes a file, on a build that carries the #222 gate | measured |
| A HARD governance block over REST terminates the whole daemon: benign request succeeds, blocked request returns an empty reply, next request is connection-refused | measured |
| `race` does not execute a single-block file even at `elevated`, so it cannot be used to test entry-point coverage with that input | unmeasurable |
| NAAb's `file.read` is HARD-blocked by `capabilities.filesystem.blocked_paths` while a `<<python>>` block in the SAME program reads the same file and governance reports PASS | measured |
| Landlock headers are present on the development machine and the syscall returns ENOSYS, so per-process path enforcement is not portable | measured |
| `landlock_create_ruleset` returns `ENOSYS` (errno 38) on this kernel (6.18 microVM); `/sys/kernel/security/lsm` is absent so the LSM set cannot be enumerated | measured |
| `seccomp` appears exactly ONCE in the entire source tree, inside an error-message string — there is no seccomp policy anywhere | measured |
| The polyglot path bypass depends on the sandbox level AND on which executor runs: at `standard`, subprocess languages are contained but the IN-PROCESS Python executor reads through the policy | measured |
| A project configured `allowed_paths: ["."]` reads its own `govern.json`; the same config with `allowed_paths` empty cannot. One broad allow voids `addGovernanceProtectedPaths()` | measured |
| `checkPathAccess()` contained two precedence rules — capabilities let any allow cancel every block, the agent overlay applied blocks first and unconditionally | traced |

The last two together are the source-of-truth problem: the configuration file
describes a path policy, and that policy reaches NAAb's own standard library and
nothing else. A reader of `govern.json` cannot tell.

## The design

**One policy. Two enforcement mechanisms. Never a silent gap between them.**

A function call cannot span a process edge, so "call the decision function
everywhere" is not implementable as stated. What can be everywhere is the
policy. The enforcement is two different machines, and the requirement is that
neither silently claims the other's coverage.

1. **In process**: one decision function, `decide(subject, action, resource)`,
   fed by the governance config, called by the standard library, the agent role
   checks, the polyglot dispatcher and the request handlers. Today those are
   four code paths with three different vocabularies for paths.
2. **Absent context denies**: a missing sandbox yields a deny-all policy rather
   than no policy. Forgetting to install enforcement then fails closed and
   loudly.
3. **At the process edge**: the same policy compiles into whatever the operating
   system will enforce, and the runtime reports which mechanism it got. Where
   the platform provides none, NAAb says so at load time rather than letting the
   config imply a coverage it does not have.

## Staging

Each stage is verifiable on its own, and each test is written before the change
it protects so that it starts red.

1. **Entry-point parity harness.** One scenario, run through every entry point
   that can execute code, asserting identical verdicts. Starts red on the REST
   arm. Enumerated from the binary's own subcommand list where possible, per the
   rule in `investigation-method.md`: a list you typed is correct on the day you
   typed it.
2. **Invert the default.** Absent sandbox denies; the open entry points install
   policy explicitly. Stage 1 turns green. This is the change with real blast
   radius and needs its own survey of everything that currently runs with no
   sandbox by accident.
3. **Collapse the path vocabularies** into the single decision function, with
   precedence decided once and most specific winning. This is also the fix for
   F9, where a broad allowed path currently cancels a specific blocked path.
   *Done.* `decidePathAccess()` is that function, and both layers of
   `checkPathAccess()` now call it. Precedence is longest-prefix-wins with ties
   denying; the agent overlay passes `DenyWins` because a role narrows the
   project policy and must never widen it.

   One vocabulary is deliberately left outside it. `Sandbox::isPathAllowed()`
   has an allow list and no deny list, so it has no precedence to unify — its
   fragmentation is a duplicate MATCHER, not a second answer to the same
   question, and folding it in would be a refactor with no verdict to change.
   Stage 4 is where the sandbox and the governance policy have to agree.
4. **Process edge.** Compile the policy to an operating system ruleset where
   available, report the mechanism on the governance dashboard, and warn when
   the configuration promises more than the platform can deliver.

   *Split, and only the second half shipped.* The warning is `CONTRA-013`: when
   a path policy is configured and the sandbox level permits polyglot
   execution, governance reports that the rules are enforced inside NAAb's
   standard library only. Hardcoded ADVISORY, unlike every other `CONTRA`,
   because those name two config keys that disagree and this one names a limit
   of the engine — no edit to `govern.json` makes the rules reach a child
   runtime, so blocking would punish an operator for something they cannot fix.

   The enforcement half is **not implemented, deliberately**. Landlock is the
   only candidate mechanism and `landlock_create_ruleset` returns `ENOSYS` on
   this kernel, so the enforcing path could be written but never executed here.
   Shipping an unverifiable enforcement path is the exact shape this campaign
   keeps finding to be worse than a stated absence: it would read as coverage
   in the source and in `govern.json` while never having run. The measured
   table below is what a future implementation has to beat.

   *2026-12-02:* the premise changed. On the current container kernel
   (`6.18.44-fc-v1098`) Landlock answers ABI 7 and refuses a read outside its
   rules (open-investigations A250, verified with a control), so the enforcing
   path could now be executed here. The CI kernels were unmeasured then; Bundle 24
   PR 1's probe read Landlock ABI 8 on every Linux CI job later that day
   (`docs/plan-os-confinement.md`). Reopening
   this half is the owner's decision. Also recorded then: the in-process half
   below is narrower than "held" -- embedded Python's hook does not see
   `_posixsubprocess.fork_exec` or `ctypes` (A249) -- and CONTRA-013 says
   nothing about `filesystem.mode` or `network.enabled: false` (A250).
   Reopened the same day as Bundle 24, by the owner's decisions:
   `docs/plan-os-confinement.md` holds the design, the probe that measures
   each CI kernel first (`tools/oscage/probe.py`), and what is still not
   covered.

   *2026-12-04:* the enforcement half is built for the program's child
   processes (Bundle 24 PR 3): under `mode: enforce` on Linux with Landlock,
   NAAb compiles the run's file and network policy, and the files governance
   protects, into a ruleset applied to each child between fork and exec. It is
   executed here, and every arm of `tests/security/test_os_confinement.sh` has
   a matched control under `tools/oscage/no_landlock.py`. Where Landlock is
   missing the reporting half below still describes the run, and
   `security.os_confinement: "required"` refuses instead. The measured table
   below is the no-Landlock case.

   What the bypass actually looks like, measured per level — note that TWO
   mechanisms shape it, and that the default enforce posture leaks:

   | sandbox level | subprocess language | in-process Python |
   |---|---|---|
   | `restricted` | refused (#222 registry gate) | refused |
   | `standard` (the enforce default) | contained (no fork/exec) | **reads the file** |
   | `elevated` | **reads the file** | **reads the file** |
   | `unrestricted` | **reads the file** | **reads the file** |

   `SubprocessContainment` is doing its job at `standard`. The embedded Python
   executor slips past it by never forking, so there is nothing to contain.
   That is the hole a real stage 4 has to close, and it is narrower than
   "polyglot bypasses the path policy".

   *In-process half closed.* The embedded executor is not across a process
   edge, and since #209 it has an in-process call site: the audit hook. It now
   asks the stage-3 decision function (`pathPolicyDenial()` -- `checkPathAccess()`
   with enforcement off) as well as the sandbox, and the VM's async worker
   inherits the governance engine it needs to. Re-measured with every language:

   | sandbox level | shell / ruby / node | PHP | in-process Python | JavaScript |
   |---|---|---|---|---|
   | `restricted` | refused | refused | refused | refused |
   | `standard` | contained | **reads the file** | held | held (no filesystem API) |
   | `elevated` | **reads the file** | **reads the file** | held | held |

   PHP reading at `standard` is new information: its executor escapes
   `SubprocessContainment` there. It is open, and it is why `CONTRA-013` still
   fires at `standard`. Tests: `test_python_path_policy.sh`,
   `test_path_policy_reach.sh` PR-07/PR-07b.

Stages 1 and 2 close the class. Stage 3 made the precedence one decision, and
stage 4's reporting half makes the file state its own boundary. The file is now
truthful about what it covers; making it cover MORE is unfinished work, not a
documentation problem.

## Standing rules this campaign produced

Both are already in `investigation-method.md` and are repeated here because they
are why the stages are ordered this way.

- **Enumerate from the system, not from the report.** The audit named two
  ungated languages. Enumerating the registry found three. A test built from the
  report would have gone green with a hole still open.
- **A fixture built by hand can grant the property you are testing for.** The
  negative arm must be built by omission, not by neutralisation.
