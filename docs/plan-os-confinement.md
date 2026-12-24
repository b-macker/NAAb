# Plan: OS-level confinement for polyglot code (Bundle 24)

Status (2026-12-07): PR 1, the probe, merged as `8b6904ee` (#413); its CI measured the four Linux runners and the owner decided the gate (decisions 6 and 7). PR 2 merged as `63467c8d` (#415), with decisions 8-10 on what it found. PR 3 merged as `839b9b29` (#416), with decisions 11-16. PR 4 merged as `21ee00bd` (#418), with decisions 17-23 and A261 folded in by the owner. PR 5 merged as `b04b6fe9` (#419), with decisions 24-30. PR 6 closes what Bundles 23 and 24 left open, by decisions 31-35; see "As built" under PR 6.

## Why

NAAb's path, network and exec rules are checked inside NAAb: in the standard library, in embedded Python's audit hook, and in the language gate. A separate-process language (shell, PHP, Ruby, Node, Go, Rust, C++, TypeScript) is outside all of them once it runs. CONTRA-013 says so as an ADVISORY. The 2026-12-02 investigation (`docs/open-investigations.md` A249-A252) found three things:

- **A249.** Embedded Python's hook is a check, not a wall. `_posixsubprocess.fork_exec` raises no audit event, and `ctypes`, `os.chmod`, `utime`, `listdir` and `mkdir` are not handled.
- **A250.**
  - CONTRA-013 warns only for path lists.
  - The decision not to build OS enforcement (`docs/plan-enforcement-boundaries.md`, stage 4) rested on `landlock_create_ruleset` returning ENOSYS. On the 2026-12-02 container kernel it answers ABI 7.
- **A251.** A block's time limit kills one pid, so work the block started finishes afterwards.

## The owner's decisions (2026-12-02)

1. **Scope:** Landlock, A251 (process groups), and A249/A250's in-process fixes. A252 stays open, except the signal case in decision 5.
2. **No Landlock** (an old kernel, macOS, Windows): warn as CONTRA-013 does. `security.os_confinement: "required"` refuses instead. The key only tightens.
3. **A blocked path inside an allowed tree fails closed.** Each sibling gets rights; an ancestor of a blocked or engine-protected path gets none. The load line reports the side effect.
4. **Embedded Python** runs on one dedicated Landlock-restricted thread, if the probe supports it (see the gate).
5. **Signals:** naab-lang kills every registered child group on SIGINT, SIGTERM and SIGHUP, then dies of the signal.
6. **PR 4 is a wall, not a check** (the gate, 2026-12-02). While OS confinement applies, a Python block may not load ctypes. That closes the two L9 vectors that escape any thread-scoped domain: a C signal handler and a C fork handler. Finalizers, `os.register_at_fork` and `atexit` are measured inside the engine before anything is called a wall. A project that uses ctypes in a Python block is refused under confinement.
7. **Compile steps get the toolchain's own directories, never the whole home directory** (the gate, 2026-12-02). They get TMPDIR, /proc, /dev, Go's build and module caches, and Rust's `CARGO_HOME` and `RUSTUP_HOME`. The home directory holds `~/.naab/trusted-keys`. PR 3 measures that Go and Rust still compile that way, and refuses rather than widens if they do not.
8. **A254 is fixed in PR 2** (2026-12-03): every audit event that carries a `dir_fd` is judged at the descriptor's directory, and a descriptor that cannot be read back is refused. `os.open(..., dir_fd=)` stays for PR 4: its event carries no `dir_fd`.
9. **A255 is fixed in PR 2** (2026-12-03): `os.link`'s source is judged as a write too.
10. **A256 is fixed in PR 2** (2026-12-03): a `bytes` path, or a name that is not UTF-8, is read as the bytes the OS is given and judged; one the hook cannot read is refused.
11. **Listing a directory whose blocked entries below it are all files is allowed** (2026-12-03, PR 3). Such a directory gets READ_DIR, so `ls`, globs and `find .` work in the project root; a listing shows names only, as `file.list_dir()` does. A directory with a blocked directory below it is not listed.
12. **Confinement is on by default under enforce, where Landlock exists** (2026-12-03). The load line names the side effect of decision 3, and the CHANGELOG carries a migration note.
13. **It applies at every sandbox level under enforce, `unrestricted` included; audit and off confine nothing** (2026-12-03).
14. **A Go block builds with a scratch `GOCACHE` of its own** (2026-12-03), stricter than decision 7's letter: a shared cache is a channel between runs.
15. **The living-script examples' config operator moves outside the program** (2026-12-03). The program writes the requested change into `operator/`; a process the launcher starts applies it to `govern.json` and signs it, holding the key. The program never touches its own governance or the key.
16. **Keep the per-block caches for Go and Zig** (2026-12-03), confirmed after the cost was corrected: about 4.1 s for a Go block against about 0.3 s with a warm shared cache, and 5.5-7 s for Zig against about 1.7 s (observed, one run each). An earlier figure given to the owner (2.6 s against 2.3 s) measured something else and understated it.
17. **One confined partner thread per caller** (PR 4; made in another session before 2026-12-06, relayed by the owner). Each NAAb thread that runs a Python block -- the main program, each `async fn`, an agent tool -- hands its blocks to its own partner thread, which runs them under Landlock. Blocks from different callers still overlap, as they do today.
18. **Under confinement a Python block may not load `ctypes`, `cffi`'s backend or an extension module from outside the interpreter's install** (PR 4; same session). Any native code loaded into NAAb escapes a thread's Landlock domain the way ctypes does (a C signal or fork handler runs on another thread), and Landlock cannot stop code being mapped, only executed.
19. **The Python thread gets the same file rules as a child** (PR 4; same session), accepting Review 1's consequence: `open("out.txt", "w")` in a directory that holds `govern.json` is refused while NAAb's own `file.write` may allow it.
20. **At Landlock's 16-layer limit, refuse further Python blocks** (PR 4; same session).
21. **No `/proc` for the Python thread** (2026-12-06, A269). Stricter than decision 19: a block read a `blocked_read` value out of NAAb's memory through `/proc/self/mem`, which Landlock's `/proc` grant and its ptrace check (same thread group) both let through. Where Landlock is absent, the hook refuses `/proc/<id>/mem` and `environ` by path.
22. **A fresh partner whenever its policy changes** (2026-12-06). A block's ruleset depends on its function scope and role, so a caller's blocks can need different rulesets; stacking them would refuse a later `main` write after a function block without `FS_WRITE`. A partner therefore holds one layer, and decision 20 is a backstop: it fires only when naab-lang already runs inside 15 inherited layers. A thread a block started keeps the domain it started with; a later reload reaches it through the hook only.
23. **The hook also asks the filesystem gate** (2026-12-06, A270): the mode, the role's action matrix and the function scope, decide-only, carried to the Python thread, so a scope or role without `FS_WRITE` stops a Python write where Landlock is absent too.
24. **`required` refuses a project at startup when embedded Python can run and cannot be confined** (2026-12-06), as it does for separate-process languages, with the same ABI thresholds. The evidence: under `required` without Landlock, a project whose only polyglot language was embedded Python started, had its block refused, and ended exit 0 `Governance: PASS`, while the same config with shell enabled was refused at startup (exit 4) (observed, one run each, `no_landlock.py`). Decision 2 already said `required` refuses instead of warning, and since PR 4 the warning names embedded Python. Tightening; no shipped config sets `required`.
25. **A block refused because it could not be confined goes through `enforce()`** (2026-12-06), rule `security.os_confinement`, for Python blocks and child processes alike: HARD (uncatchable, exit 3) when the project sets `required`, DETECT otherwise (catchable, as before, now recorded). The evidence: the refusal was a bare error, caught by a NAAb `try`, with 0 `RuleViolation` rows and `Governance: PASS` (observed, one run). Accepted with the trade-off named: under `required`, a partner thread that cannot start (non-root at `standard` while another block holds the process limit) ends the run.
26. **Decision 3's load line names every directory the side effect reaches**, not only the project's (2026-12-06): project directories first, then the others, capped with a count, and worded for an ancestor ("a protected path is in or below it"). The evidence: on a project under `/tmp`, a confined block could not create files in `/tmp`, the project's parent, `$HOME` and `~/.naab`, and the line named only the project (observed, one run, beside a `no_landlock.py` control where all five creates succeeded). The project filter came in with PR 3 with no recorded reason.
27. **Decisions 24-26 are built in PR 5** (2026-12-06), with the template's stale `security` comment ("not covered: code loaded into NAAb's own process", which PR 4 changed for embedded Python).
28. **`naab-lang run` takes SIGINT from CPython** (2026-12-06), unless SIGINT was already ignored when naab-lang started (a background job). Ctrl-C then kills the registered child groups and ends the run by SIGINT. The evidence: SIGINT stopped naab-lang in none of the cases measured on `21ee00bd` -- a pure NAAb loop (still running 15 s later), a shell block, a Python block on the confined partner and on the main thread without Landlock, audit mode -- each ran on to exit 0 `Governance: PASS` (observed, one run each, the signal sent to naab-lang alone). `python_c_init()` runs `Py_Initialize()` at startup whatever the program, so SIGINT is caught (`/proc/<pid>/status` SigCgt) by a handler that only sets a flag nothing acts on in time. Review 6's "install only over a default disposition" would have left Ctrl-C doing nothing. The REPL and the servers keep CPython's handler. Python code can no longer catch KeyboardInterrupt -- measured, it never received one.
29. **In an MCP or REST worker the program's children stay in the worker's group** (2026-12-06, Review 4). The server SIGKILLs that group on cancel, on its deadline and after every normal exit, which already removes what a call leaves behind (traced, `src/api/worker.cpp`); a child in a group of its own would escape it. Inside a call a block timeout then stops only the direct child, and the rest dies when the call ends. `runWorker()` marks its workers, so every server gets this.
30. **When a child the program started ends, its group is deregistered, not killed** (2026-12-06), before the child is reaped, so a reused group number is never signalled. A background job the child left keeps running, as today: A252's normal-exit case stays open (decision 1). Timeouts and SIGINT, SIGTERM and SIGHUP kill the groups whose child is still running.
31. **A272: narrowing sticks** (2026-12-06, PR 6). Once an embedded Python block has run under a function scope or a role, every later judgment the audit hook and the confined thread make from a scope or role is made against every scope and role a Python block has run under since the process started, and refuses if any of them refuses. It is never widened. The reason it is not a list of registration routes: a `gc` callback, a finalizer, a weakref callback, a profile hook and a monkeypatched module function are all code one block leaves for another to run, and no list covers the last. The cost, accepted: Python in a wider scope that runs after a narrower block is refused what the narrower one could not do. The one config in the tree that gives Python functions different scopes (`examples/agent_harness`) has a single Python block (traced).
32. **A273: one embedded Python block runs at a time** (2026-12-06, PR 6), process-wide, and the executor's own stdout-capture names leave the shared namespace. This keeps what `docs/GOVERNANCE-LIMITS.md` 2.3 documents -- a variable one block sets is visible to later blocks -- exactly. The cost, accepted: `async fn`s' Python blocks no longer overlap while one sleeps or waits on I/O, and time spent waiting counts toward the waiting block's time limit.
33. **A266: a stage can declare what it validates** (2026-12-06, PR 6): `"validates": {"stage": <agent stage>, "field": <bool field this stage writes>}`, with optional `detail` (a string field) and `evidence` (an int field). After the declaring stage's visit commits, the engine records the bool as a validation of that agent stage's handle, as `agent.record_validation()` would. The loader refuses a judged stage that is not an agent stage, a field that is not a bool the declaring stage writes, and a stage that judges itself.
34. **A268: `examples/agent_harness` checks recall, and says what each pass rested on** (2026-12-06, PR 6): a step fails when a planted defect in its files is never claimed (the shape version's auditor's rule, AHS-18), and each step's validation passes its `verified` count as `evidence_count`. **As built, the recall half only** (2026-12-07): the evidence half, measured on the stub, charges an honest run -- the steps verify 3, 3 and 2 defects, S22 reads the last pass as evidence shrinking, and a failure is scored at exit (coherence 1.0000 -> 0.8500). Not built; returned to the owner (A268).
35. **The rest of PR 6's scope** (2026-12-06): A274-A277 are fixed as their records propose; A258's suite is rewritten to test taint; A253, the protection map's `root` section, is compared in a CI job run as root; A248's (b)-(d) get arms, and (a), client certificates, stays the owner's call. The `--server-worker` flag passed by hand is recorded as A278, the owner's call.
36. **A Python block that would run as a separate program is refused where the system cannot confine it** (2026-12-24, A364), under enforce on Linux and macOS, with decision 25's rule and levels. Since A364 NAAb loads the machine's Python instead of linking one, so on a machine without its shared library a block runs through `python3`, outside the hooks that hold Python inside NAAb. The owner was asked about the case without Landlock and chose refusal so that nothing is weaker than before. Measuring that found more kinds of rule Landlock does not hold (the sandbox's own limits, the network rules, blocked imports), and they are refused by the same rule: at `standard`, the default under enforce, a separate Python block therefore never runs. Where one does run, it can still change a protected file's permissions, owner and times, like every separate program (CONTRA-013); that is the one thing left weaker, and the owner's to close by refusing there too.

One choice in PR 3 is mine, reported rather than decided: `security.os_confinement` is ratchet class `startup`, as `security.sandbox_level` is (Review 10). `"required"` is checked once, before the program runs, so a reload that set it would be accepted and enforced nowhere.

Order: PR 1 the probe; PR 2 the in-process fixes; the decision gate; PR 3 Landlock for child processes and the key; PR 4 embedded Python's thread; PR 5 process groups. Each PR is made from master after the previous one merges.

## PR 1 -- the probe (report-only)

`tools/oscage/probe.py` is stdlib Python. It calls Landlock through ctypes, using syscalls 444-446, the same numbers on every architecture.

- **Isolation:** every arm runs in a forked child, so the probe itself is never restricted.
- **Outcomes:** each arm reports PASS, FAIL, UNMEASURABLE or INFO, with its evidence. One rule decides every enforcement arm (`judge()`):
  - no PASS without every control holding;
  - an answer that is neither a refusal nor `allowed` (a truncated report, a timeout, an interface this Python lacks) is UNMEASURABLE, never FAIL.
- **Exit status:** 0 is a report, whatever the kernel supports. 2 means an arm's controls did not hold. It never exits 1.

| Arm | Measures |
|---|---|
| L0 | kernel, architecture, euid, OS, Python, CI image (INFO) |
| L1 | the ABI. ENOSYS, EOPNOTSUPP (not enabled at boot) and EPERM (a seccomp filter) are results |
| L2, L3 | read; write and new files: refused outside the rules, allowed inside (controls) |
| L4 | decision 3's shape: a blocked directory refused, its siblings writable, a new file in the ancestor refused (the side effect) |
| L5 | TCP connect refused without a granted port, a granted port accepted; the listener's accept count is the observable (ABI 4+) |
| L6 | thread scope: the restricted thread and a thread it starts are refused; a sibling and main are not |
| L7 | exec refused on a restricted thread (`subprocess.run` and `_posixsubprocess.fork_exec`); `dlopen` still works |
| L8 | a child exec'd from a restricted thread inherits the domain; a child of main does not |
| L9 | CPython code a restricted thread registers that runs elsewhere: a ctypes signal handler, a finalizer, a C atfork handler, `os.register_at_fork`, `atexit` |
| L10 | what bash, php, node, ruby, python3, tsx and compiled go/rust/c++ need under a minimal ruleset, as a ladder: base, then +TMPDIR, then /proc and /dev, then HOME (report-only) |
| L11 | seccomp and user namespaces (INFO) |
| L12 | a confined child that may read `/` opening its parent's `/proc/<pid>/environ` (opened, never read) |
| L13 | rule semantics the compiler must respect (INFO): a directory right on a file rule, a rename across directories without REFER, O_TRUNC without TRUNCATE |

**Its test** is `tests/self-audit/test_oscage_probe.sh`, OP-00..OP-09, registered in `run-all-tests.sh`.

- **Plants:**
  - `--plant-enosys` gives no PASS or FAIL from any Landlock arm, exit 0.
  - `--plant-unenforced` (restrict_self "succeeds" and restricts nothing) gives L2 FAIL, exit 0.
  - `--plant-control-fail` gives L2 UNMEASURABLE, exit 2.
- **Other arms:** a misspelt plant is refused; a non-Linux, no-libc run reads UNMEASURABLE; nothing is left in TMPDIR.
- **Kill table:** 12 mutants, each red as root and as nobody.

**CI:** report-only steps in four jobs write the table to the job summary and the evidence to an artifact, and never fail the job. The jobs are `ci.yml` Build & Test and Build & Test (non-root, as the test user), `windows.yml` build-linux, and `sanitizers.yml` ThreadSanitizer.

### Measured here (observed, 2026-12-02)

The container runs kernel `6.18.44-fc-v1098`, x86_64, Landlock ABI 7, CPython 3.13. One run each as root and as nobody, plus the loops below.

- **Both users:**
  - L2-L8: PASS.
  - L9: FAIL. All five vectors ran on MainThread outside the domain: the ctypes signal handler, the finalizer, the C atfork handler, `os.register_at_fork` and `atexit`.
  - L13: a directory right on a file rule is EINVAL; a rename across directories without REFER is EXDEV; O_TRUNC without TRUNCATE is EACCES.
- **Root only:**
  - L12 FAIL: a confined child opened its parent's environ.
  - L10: tsx needs +TMPDIR. go and rust compile with +TMPDIR, /proc, /dev and HOME. C++ compiles with +TMPDIR. Every built binary and every interpreter starts with the base ruleset.
- **nobody only:**
  - L12 PASS (EACCES).
  - L10: go, rust and tsx were not on that user's PATH (UNMEASURABLE).
  - Why root differs is inferred, not traced: Landlock refuses a domain's ptrace-mode access to a process outside it, which CAP_SYS_PTRACE overrides.

Re-tracings, unmutated probe only (mutant runs excluded): L2-L8 read PASS in every run except L7's five pre-fix FAILs below. The runs were single runs as root and as nobody (not counted), 25 suite runs as nobody, and 190 looped runs as nobody: 30 one at a time and 60 four at a time before the fix, 100 four at a time after it. L9, L10 and L12 were read in the single runs, once per user as reported above.

### Found while building it

- **L7 reported a false FAIL under load.** It read its error pipe once. CPython's child writes the exec-failure report in pieces (`"OSError:"`, the hex errno, `":"`), so the parent can see the first piece alone.
  - Observed, four concurrent probes as nobody: 5 of 60 runs read `OSError:` alone and reported FAIL.
  - Observed after reading to EOF, as `subprocess.py` does: 0 of 100 under the same load. At the earlier rate an unfixed reader passes 100 runs about 0.02% of the time (computed, (55/60)^100); the captured answer, `OSError:` alone, is the stronger evidence.
  - The rule now judges such an answer UNMEASURABLE. A selftest writes the report in three delayed pieces (mutants M11, M12).
  - It first showed as one unexplained red in the suite's mutant loop. Its evidence was not kept, so that the red was this flake is inferred.
- **L7's direct `fork_exec` call broke on CI, and so did the first push of this PR.** CI's runners now use the `ubuntu-26.04` image with CPython 3.14 (observed, job log, `f2736af7`), where `_posixsubprocess.fork_exec` takes 22 arguments; L7 passed the 23 CPython 3.13 takes. `judge()` read the answer as UNMEASURABLE, as it should, and the probe exited 2; the suite then failed OP-03 (L7 must measure where an ABI is reported) and OP-05/OP-05c (exit 0 under the unenforced plant).
  - L7 now goes through `subprocess`. A set `cwd` keeps `Popen` off `posix_spawn` (traced, CPython 3.13's `Popen._execute_child`), and pass-through wrappers on `subprocess._fork_exec` and `os.posix_spawn` count the route that ran. A subject whose route did not run reads UNMEASURABLE (mutant M12).
  - 3.14 also deprecates ctypes' `_pack_` without `_layout_`, which the packed rule structure used. It is now built with `struct.pack("=Qi", ...)` (M13).
  - The 3.14 failure was not reproduced locally: running the probe under a downloaded CPython 3.14 was refused by this session's permission check. The CI log is the captured failed state, and the next CI run on 3.14 is the check of the fix.
- **build-windows failed a Linux-only selftest check** (at `f2736af7`, observed): "planted ENOSYS reads not available" called `landlock_abi()`, which answers "not Linux" first. The answer's reading is now a pure function (`read_abi_answer()`) checked on every platform, and the planted check runs on Linux only. OP-01w runs the selftest on a simulated non-Linux platform: red on the old probe with the runner's own message, green after (M14).
- **tsx left its cache in the probe's TMPDIR.** Under `--plant-unenforced` nothing is restricted, so L10's "base" step let tsx write `tsx-0/` there. "Base" now points TMPDIR at an ungranted directory inside the work directory; OP-09 is the arm.
- **L12 opens and closes the parent's environ and never reads it.** Access is decided at `open()`, so the probe never holds another process's environment. If a kernel allowed the open and refused the read, the arm would read FAIL: the false-alarm direction.

### What PR 1 does not measure

- **Inside naab-lang.** L9 runs in plain python3. naab-lang never calls `Py_Finalize` (`python_c_wrapper.c`, traced by the review), so `atexit` hooks do not run there at all. PR 4 must repeat L9 inside the engine.
- **A ctypes write to memory another thread uses.** No thread-scoped domain can stop it; not measured.
- **Compilers under the real compiled shape,** including binaries run from `~/.naab/cache`. PR 3 measures them.
- **The CI runners.** They were measured at `f0f752e1` (the gate, below). Root is still unmeasured there (A253), so L12's root case is local only.

## The decision gate (after PR 1's CI)

Per runner, matched to the head SHA: the ABI, L2-L8, L9's vectors, L10's needs and L12. Then the owner decides:

- **PR 3's access lists,** from L10 and L13.
- **Whether PR 4 proceeds, and as what.** Here L9 FAILs on every vector. A restricted thread confines what Python calls on that thread, but code it registers runs elsewhere. The review measured an atfork callback reading a file the thread was refused. So PR 4 can be:
  - a check, recorded as one, like the audit hook; or
  - a wall, only if `_ctypes` is refused while confinement is claimed and the other vectors are closed or refused.
- **Whether CI's "Build & Test" job runs as root: it does not.** L0 on #413's CI (`f2736af7`, observed): euid 1001 there and in build-linux, 1002 in the non-root job. Recorded as A253: the protection map's `root` baseline section is compared in no CI job.

### Measured on CI (observed, #413 at `f0f752e1`, one run per job, read from the job logs)

| Job | Kernel | euid | ABI | L2-L8 | L9 | L12 | L10 |
|---|---|---|---|---|---|---|---|
| Build & Test | 7.0.0-1020-azure | 1001 | 8 | all PASS | FAIL | PASS | every interpreter and built binary starts with base; tsx +TMPDIR; cpp compiles +TMPDIR; go and rust compile +TMPDIR,/proc,/dev,HOME |
| Build & Test (non-root) | same | 1002 | 8 | all PASS | FAIL | PASS | the same, except rust UNMEASURABLE (rustc not installed) |
| build-linux | same | 1001 | 8 | all PASS | FAIL | PASS | the same, except tsx UNMEASURABLE (not installed) |
| ThreadSanitizer | same | 1001 | 8 | all PASS | FAIL | PASS | the same as build-linux |

- **Image and kernel.** All four jobs ran image `ubuntu-26.04` (version 20261111.635) on kernel 7.0.0-1020-azure. That is one kernel build read four times, not four kernels. The failed first run (`f2736af7`) also had a 7.0.0-1018-aws runner (the non-root job): L2-L6 and L8 PASS there, L7 UNMEASURABLE from the probe defect fixed since.
- **L9, the same five vectors on every runner:** `ctypes_signal`, `finalizer`, `c_atfork`, `py_at_fork` and `atexit` ran on MainThread, outside the domain. `signal.signal` from the restricted thread was refused, as CPython refuses it off the main thread.
- **L7 passes on CPython 3.14** with the `fork_exec` route taken and refused. That checks the CI fix on the version that broke it.
  - The probe's own Python version is in the JSON artifact only, which this session could not download.
  - The jobs' embedded interpreter is 3.14.4 (observed in the same logs: CMake's configure line and RP-10).
  - The probe's own `python3` was inferred to be the same build at `f0f752e1`. At `73f06fd9` L0's table line printed it: CPython 3.14.4 on all four jobs (observed).
- **L13, the same on every runner:**
  - a directory right on a file rule gives EINVAL;
  - a rename across directories without REFER gives EXDEV;
  - `O_TRUNC` without TRUNCATE gives EACCES.
- **The suite** `test_oscage_probe.sh` passed in the three jobs that run the full suite; the ThreadSanitizer job runs the probe only. Every probe exited 0.
- **Doubt, checked.**
  - **Re-tracings:** one reading per job, four jobs on one kernel build, read once from the logs. This sentence and the table were then checked against the logs a second time.
  - **The check found two errors.** A first draft said the earlier AWS runner "read the same", but its L7 was UNMEASURABLE. It also said the probe ran on CPython 3.14, which is inferred, not observed. Both are corrected above.
  - **Direction of error:** the readings err toward reassurance only where the instrument does. L2-L8 PASS needs every control holding, `--plant-unenforced` turns L2 red (OP-05), and an unreadable answer reads UNMEASURABLE.
  - **What would show them wrong:** a runner kernel without ABI 4+ (L5 would read UNMEASURABLE), or a root job (L12 would read FAIL, as it does as root here).

### Decided (the owner, 2026-12-02)

- **PR 4: a wall** (decision 6). The two ctypes vectors escape by construction:
  - the kernel delivers a process-directed signal to any thread that does not block it;
  - glibc runs fork handlers on whichever thread forks. naab-lang forks each subprocess block from the thread that runs it: main or an async fn's worker, never the Python thread (traced).

  So ctypes is refused while confinement applies. The three pure-Python vectors ran outside only because the probe's unrestricted main thread ran Python. In PR 4's design all Python runs on the restricted thread, which is CPython's main thread. That they then stay inside is inferred from the design, not measured; PR 4 measures it inside naab-lang, which never calls `Py_Finalize`.
- **PR 3's compile grants** (decision 7): the toolchain's own directories, not the home directory. L10 granted the whole home directory in one step, so which of its directories Go and Rust need is unmeasured. PR 3 measures it, and refuses rather than widens.
- **The rest of PR 3's lists follow L10 and L13** as measured:
  - base read and execute on the system directories;
  - TMPDIR for tsx and every compiler;
  - masking and TRUNCATE and REFER as Review 7 says.

## PRs 2-5, and the review's findings to answer first

An adversarial review of this plan ran on 2026-12-02. Its findings, ranked by consequence, are assigned below. Each is a claim to verify on the PR's base before building, not a decided fact; tiers are as it gave them.

### PR 2 -- in-process fixes and the warning (A249 part, A250 a/b)

**Built (2026-12-03).** What it does, and what it found:

- **The hook judges every path call it sees** (one table, `kPathEvents` in `python_c_wrapper.c`):
  - chmod, chown, utime, mkdir, listdir, scandir;
  - and, by enumerating CPython's audit table rather than the plan's list, chflags and the four xattr calls.

  Each took effect on a blocked path on master (observed).
- **It judges them at the path the OS uses.** Four findings, all observed on master's build:
  - **A254:** a `dir_fd` path read against its descriptor.
  - **A255:** a hard link's source.
  - **A256:** a `bytes` path, or a name that is not UTF-8.
  - **A257:** the runtime-root carve-out. It skips the allowlists only. The root match has a directory boundary, so an operator's `PYTHONPATH` naming the project no longer exempts its blocked files.
- **CONTRA-015, and CONTRA-013's corrected text,** share one reachability helper, `separateProcessLanguageReachable()`.
- **Found while building it:** the first version of A257's fix let an allowlist answer before the blocked entries, so a blocked file under a root still read whenever `allowed_paths` was set. Two mutants survived the first suite (K9, K11); chasing why found it before any push. HR-01b pins it.
- **The carve-out's remaining limit:** under a module root the allowlist does not apply. A project on `PYTHONPATH` lets Python read its files outside `allowed_paths` that no entry blocks, as before.
- **#311's reason for leaving `os.mkdir` out was measured.** A refused mkdir under mode `"read"` is what importlib (it skips the bytecode write) and `makedirs(exist_ok)` already handle. On master an unjudged mkdir created `data/__pycache__` under mode `"read"`.
- **Not closed, and moved to PR 4:**
  - `os.open(..., dir_fd=)` reads and writes a blocked file: the open event carries no `dir_fd`. The same route refuses `shutil.rmtree` inside an allowed directory under `allowed_paths`, as on master.
  - `os.stat`, `access`, `mkfifo` and `mknod` raise no audit event.
  - `ctypes` and `_posixsubprocess`.
- **Tests:**
  - `tests/governance_v4/test_python_hook_metadata.sh`: 52 arms, red on master for every subject; kill table in its header.
  - `test_contra013_reach.sh`: CT-07 and CF-00c..CF-07.

**The plan as written:**


- **The plan:**
  - route `os.chmod`, `chown`, `utime`, `mkdir`, `listdir` and `scandir` through the hook's path policy;
  - add a directory-boundary check to `is_runtime_path()`, and check whether the project directory can appear in `sys.path` as an absolute path;
  - add CONTRA-015 (`filesystem.mode` read/none, or `network.enabled: false`, while a separate-process language can run), ADVISORY like CONTRA-013, sharing one helper with it;
  - correct CONTRA-013's text.
- **Review 13: `listdir` can break imports silently.** importlib's FileFinder lists every `sys.path` entry and swallows PermissionError. Under an `allowed_paths` allowlist, imports would vanish. Add controls that import a local module and a site-packages module under an allowlist.
- **Review 2: PR 2 no longer rests on "PR 4 covers ctypes file access".** That does not hold (L9). Leaving `ctypes.dlopen` unrefused is a decision for the gate.

### PR 3 -- Landlock for the program's child processes, and `security.os_confinement`

- **The plan:**
  - build the ruleset in the parent;
  - apply it in the child between fork and exec, with `PR_SET_NO_NEW_PRIVS` (async-signal-safe; a child that cannot be confined is not exec'd);
  - compile it from the effective rules plus every engine-protected path;
  - wire one-shot children, the persistent shell/node/ruby children (`childEnvPolicyKey()` gains the policy digest) and compile steps;
  - report the mechanism on the load line, the dashboard, `RunStart` and `naab-lang version`.
- **Review 1: decision 3's side effect hits every governed project, not "often".**
  - `govern.json` and its `.sig` are always in `blocked_paths`. With no `allowed_paths` the granted tree is `/`, so the project root, `$HOME` and `/` get no direct rights.
  - Children could not create, delete or rename there, nor list them, so `ls`, globs and `find .` would fail in the working directory.
  - A file NAAb writes in the root after the compile is invisible to the next block, for the whole run of a persistent child.
  - **Breaks:** protmap's exec arm (its marker is in the working directory), `test_refusals_enforced.sh`'s `open("M","w")` and `touch M`, and about two dozen suites (screened).
  - **Before building:** move working-directory markers into a subdirectory on the base PR. Key the ruleset on the ancestors' identity and restart persistent children when it changes. Add a "NAAb writes, then `<<sh>>` reads" arm. Say in the CHANGELOG that it applies to every project.
  - **The owner may choose** READ_DIR on ancestors whose blocked descendants are all files. That leaks names only.
- **Review 7: Landlock semantics.**
  - **Masking:** rights are masked by ABI and by file or directory, or `auto` degrades (L13 measured EINVAL here).
  - **TRUNCATE:** it goes with every write grant (L13). Below ABI 3 `truncate(2)` is unchecked, so `required` needs ABI 3+ when writes are restricted.
  - **REFER:** without it, renames and links across directories are EXDEV, so `mv` copies and `ln` fails.
  - **IOCTL_DEV:** it refuses `/dev/tty` ioctls.
  - **Metadata (the review's claim from Landlock's documentation, not measured here):** Landlock never covers chmod, chown, utime, xattr or stat. A child can still `chmod` `govern.json.sig`, so CONTRA-013/015 keep warning about metadata.
  - **/proc:** a `/proc` rule is needed (L12 FAIL as root). Sibling-expanding `/proc` at compile time leaves the child's own `/proc/self` unreadable; consider `PR_SET_DUMPABLE(0)`.
  - **Links:** `O_PATH` follows symlinks, so open with `O_NOFOLLOW` and decide by the canonical target. Bind mounts and hard links bypass the rules; record that. An allowed path that does not exist at compile time gets no rule.
  - **Output files:** stdout and stderr are `$TMPDIR/naab_out_*` files, so writing to `/dev/stderr` needs file rules on them.
- **Review 8: scope and NO_NEW_PRIVS.**
  - `fromCurrentSandbox()` returns early with no sandbox or at `unrestricted`. Decide what confinement means there, and with `required`.
  - List each route: `process.run`, prerequisite commands, version probes.
  - NO_NEW_PRIVS is new for persistent children and compile steps. At `elevated`, `sudo`, `su` and capability `ping` stop working. Announce it.
- **Decision 7: compile steps get TMPDIR, /proc, /dev and the toolchain's own directories, never the home directory.** Measure Go and Rust compiling with exactly those grants, and refuse rather than widen when they do not.
- **Review 9: toolchains.** L10 measures start-up and a built binary. `go build` needs a writable GOCACHE, and Go and C++ blocks run binaries from `~/.naab/cache`. Add compiler arms under the real compiled shape.
- **Review 10: `required` only at load.** As a ratchet `order`, a reload to `required` would be accepted and enforced nowhere. Classify it `startup`, as `security.sandbox_level` is, or check it at every launch.
- **Review 11: the protmap baseline needs an ABI dimension** beside root and non-root. `tools/oscage/no_landlock.py` (a stdlib seccomp filter answering ENOSYS for 444-446) is feasible; NO_NEW_PRIVS then applies to every arm run under it.
- **Review 12: build.** Define the Landlock constants locally; older headers lack `<linux/landlock.h>`. Exclude Android, or probe in a forked child.

### PR 3 -- as built (2026-12-04)

- **Mechanics** (`include/naab/landlock.h`, `src/runtime/landlock.cpp`): the syscalls by number and the constants defined locally (Review 12); rights masked by ABI and by file or directory (Review 7); `TRUNCATE` with every write grant from ABI 3, `REFER` from ABI 2, `IOCTL_DEV` never handled. A rule's path is opened `O_PATH | O_NOFOLLOW`, and the compiler decides by canonical path. The ruleset is built in the parent; the child, between fork and exec and async-signal-safe, sets `PR_SET_NO_NEW_PRIVS`, drops `CAP_SYS_ADMIN` and `CAP_PERFMON` from its bounding set (M2: either one let a root child open its parent's environ under Landlock's ptrace scoping; the plan's guess, `CAP_SYS_PTRACE`, was wrong), and restricts itself. A child that cannot be confined writes one line and exits without exec'ing.
- **The policy compiler** (`src/runtime/os_confinement.cpp`): per right class -- read+execute, list, write -- a directory gets a rule only when no entry relevant to that class lies strictly below it; otherwise its children are visited (symbolic links skipped: their target's own place decides). Each decision is `decidePathAccess()`, the standard library's own function, so precedence has one copy. The inputs: the mode, `allowed_paths`/`blocked_paths`, the role's paths and action matrix, a refusing function scope, a lease, the manifest's files, and every engine-protected path (blocked paths, evidence logs, engine state and state directories, project-context files that wrote a rule, plugin files, the files a plugin's load read and its lookup places, each plugin's folder, guidance sources with their SQLite sidecars, and a command or MCP source's program files). Base read+execute on `/usr`, `/lib*`, `/bin`, `/sbin`, `/opt`, `/etc`, `/proc`, `/dev`; write on `/dev/null`, `/dev/zero`, `/dev/full`, `/dev/tty`, `/dev/pts`. Network from ABI 4: connect and bind handled, `allowed_ports` granted for connect.
- **Wired:** `execute_subprocess_with_pipes()` (one-shot children: subprocess languages, `process.run`, compiled binaries, runtime-version probes, and every compile step, through `compileStepFor()`, which adds the step's scratch directory and the toolchain's own directories, decision 7), and `PersistentProcessExecutor::start()` (shell, node, ruby; the policy digest joins the restart key, so a changed policy restarts the child). A child that cannot create files in its TMPDIR gets a private `naab_ctmp_` directory, removed when the child ends or, for a persistent child, at exit (`include/naab/exit_cleanup.h`: `_exit()` skips destructors, and the first version left one behind on every run). **Not wired, by design:** prerequisite checks (`operator_child`), hooks and guidance command and MCP sources (their own spawn paths), the in-process languages.
- **The key:** `security.os_confinement` `"auto"` | `"required"`, refused when any other value (`checkRestrictionTypes()`), inherited as `"required"` through `extends`, ratchet class `startup`. `"required"` refuses before the program runs when a separate-process language can run and the kernel lacks ABI 3 (files), or ABI 4 with the network off or `allowed_ports` set; the spawn path refuses as a backstop.
- **Reported:** the load line (`osConfinementStatus()`) and decision 3's side effect naming the directories (`osConfinementSideEffect()`), the dashboard's `| OS:` field, `RunStart`'s `confinement` field, `naab-lang version`. CONTRA-013 and CONTRA-015 say what Landlock covers when it applies and that nothing does when it does not.
- **The review's items:** Review 1 -- working-directory markers moved into subdirectories in the suites that wrote them (group B), decision 11, persistent children restarted on a changed policy, and OC-13 (NAAb writes a file, a `<<sh>>` child then reads it). Review 7 -- as above; metadata (chmod, chown, utime) and hard links made before the run are not covered and CONTRA-013 says so. Review 8 -- decision 13; NO_NEW_PRIVS in the CHANGELOG's migration notes. Review 9 -- `test_os_confinement.sh` OC-L arms compile and run every installed language. Review 10 -- `startup`. Review 11 -- `tools/oscage/no_landlock.py`; `test_protection_map.sh` reads UNMEASURABLE below ABI 4 and PM-03L measures the no-Landlock case.
- **Measured** (observed, root, ABI 7, the branch's build, one run each unless said): all 11 installed languages start, compile and run and none reads a blocked file, under the default policy and under `allowed_paths: ["./data"]`; on master's build all 11 read it. The protection map: every OPEN cell contained (root 39 of 39; `nobody` 30 of 36 measured, 6 Rust cells inferred), and without Landlock the same instrument reproduces the October root baseline cell for cell. Decision 14's cost: see decision 16.
- **What it broke, and how each was handled:** fixtures that wrote markers into a project root (moved into subdirectories); suites and examples whose program rewrote its own `govern.json` through a child (the external swap operator in `tests/helpers/config_swap.sh`, now with a `.swapq` request directory; decision 15 for living-script); arms that pinned CONTRA-013's limit (each now measured both sides, with and without Landlock: RC-12, sh_limit/sh_landlock, PW-11, EV-SH, PR-07, the CONTRA-013/015 CF arms). Two of those pinned arms had started reading SKIP instead of failing (EV-SH, PR-07); a screen of the suites that pin CONTRA-013's limit found them. The skip-count comparison of every suite against master's run (`tools/testrunner/parallel.py compare`, observed 2026-12-04, one run each) found four more whose control block wrote its marker beside `govern.json`, so the arm read UNMEASURABLE while the suite stayed green: `test_polyglot_gate_coverage.sh` (18 languages "do not run at elevated"), `test_capability_mirrors.sh` (CM-01c, CM-01, CM-02, CM-05), `test_refusals_enforced.sh` (RE-34c, RE-34) and `test_readme_claims.sh` RC-14. Each now writes under a subdirectory and is back to master's count. A regex screen for subprocess blocks writing a bare file name (screened: computed paths and other write forms are not seen) found nothing else; its two `touch govern.json` hits still reload, because Landlock does not govern a timestamp. The same comparison found the protection map's `go/net/unrestricted/shell` cell past Go's 30 s block limit when a four-unit pool ran beside the map's own four jobs (each Go block compiles from scratch, decision 14; about 5 s at the map's own load). `parallel.py` now runs the map in its exclusive lane; its configuration and baseline are unchanged.
- **Mutants** (the kill table in `test_os_confinement.sh`'s header, observed 2026-12-04, root, ABI 7, one run each): 24, each applied to a worktree copy and rebuilt. 22 turn their arms red. Five of those survived the first version of the suite and led to arms: K9 and K16 (a compile step's own grants; every arm granted TMPDIR anyway) to OC-LR, and K21-K23 (the write-protected list) to OC-W -- a protected file beside `govern.json` is decided entry by entry because `govern.json` itself opens that directory, so the list is load-bearing only for a protected file in a subdirectory. Two survive by construction (traced): K13, an operator prerequisite confined, because prerequisites run during the config load before the run's engine is current; K24, `.naab_cache` dropped from the list, because it always sits beside `govern.json`.
- **Found while building it:** A258, A259, A260 (`docs/open-investigations.md`). And by build-windows on the PR's first push (`49308906`, observed): the "not available" load line ended `(CONTRA-013)`, so on a host without Landlock every enforce run printed a line naming the advisory, path rules or not, and three suites that count CONTRA-013 lines read it as the advisory (`test_path_policy_reach.sh` PR-06, `test_governance_validity.sh` T22/T23, `test_readme_claims.sh` RC-15). The line no longer names it; `test_os_confinement.sh` OC-19n checks that case on Linux under `no_landlock.py`, so it no longer needs a Windows runner to show.

### PR 4 -- embedded Python on a restricted thread (a wall, by decision 6)

- **The plan:** `Py_Initialize` and every block run on one long-lived thread that applies the in-process policy, with EXECUTE denied when shell is off. A tighter reload stacks a new domain.
- **Review 2, and L9 here:** the thread does not contain code it registers. See the gate.
- **From PR 2:** the thread must also close `os.open(..., dir_fd=)` (A254: the open event carries no `dir_fd`, so the hook judges it against the working directory), which also ends the `shutil.rmtree` refusal under `allowed_paths`; and `os.stat`/`access`/`mkfifo`/`mknod`, which raise no audit event. `test_python_hook_metadata.sh` HF-P1 and HF-P2 pin both directions of the open route today.
- **Decision 6:** refuse loading ctypes in a Python block while confinement applies, beside a control that it loads without confinement. Repeat L9 inside naab-lang (finalizer, `os.register_at_fork`, `atexit`, and a signal handler installed with `signal.signal`) before calling the thread a wall. A vector that runs outside the domain there is closed or refused, never recorded as covered.
- **Review 3: timeouts and context.**
  - Timeout interrupts are keyed on the thread that armed the deadline, and the audit hook reads the sandbox and engine from thread-locals. So per-task timeouts, nested deadlines, the async per-task sandbox snapshot and the async VM's engine (A65) would not reach the thread.
  - **Change:** each work item carries the caller's key, deadline, sandbox snapshot and engine. Keep `test_timeout_reach.sh`'s W arms and PY-07 as gates.
  - **Concurrency:** serialising stops async fns' I/O from overlapping, and two blocks that talk to each other deadlock. Measure concurrency before and after.
  - **Layers:** stacking a domain per reload reaches Landlock's 16-layer limit (E2BIG). Fail closed there.
- **Review 1:** `open("out.json", "w")` in the working directory would be refused while `file.write` allows it, breaking the "same decision as `file.read`" invariant.

### PR 4 -- as built (2026-12-06)

- **What runs where.** `naab::pyconf::runEmbeddedPython()` (`src/runtime/python_confinement.cpp`) is the one route: `PythonCExecutor::executeWithReturn()` and `execute()` hand it the whole block. Under enforce with Landlock it runs the block on the caller's partner thread (decision 17) -- a caller holding no engine of its own takes the run's, as the hook does (A281, fixed in Bundle 22 PR 4) -- which restricted itself with `childConfinementPlan()` for that caller: the child's file rules (decision 19), the interpreter's module roots as runtime reads, nothing under `/proc` (a new `ChildConfinementNeeds::deny`, decision 21) and no EXECUTE unless the sandbox lets the program start processes. The plan's "one long-lived thread, stacking a domain per reload" became one partner per caller, replaced when its ruleset changes (decision 22), so a thread holds one layer; E2BIG refuses the block (decision 20).
- **Context, per Review 3.** Each job carries the caller's engine, sandbox config, function stack, tool role, check location and subject, agent-turn mark, and its key as the timeout owner (`python_c_set_running_owner()`: `python_c_interrupt()` now matches an execution's owner as well as its own ident). `test_timeout_reach.sh`, `test_vm_async_governance.sh` and the hook suites pass unchanged (observed, this container).
- **Cost.** The plan walk took about 20 ms per block in a small project (observed: 200 trivial blocks 4.97 s against 0.32 s unconfined). Each caller keeps its plan while the rules object, `childConfinementInputs()`, the exec decision and every directory the walk listed are unchanged (`ChildConfinementPlan::listed`, re-stat'ed per block): 0.34 s. PC-11 is the arm that fails if a new file in a listed directory does not re-plan.
- **Concurrency.** Four `async fn`s each sleeping 1 s in a block: about 1.1 s on master and on this branch (3 runs each, observed), so callers' blocks still overlap. The same probe found A273 (shared globals), on both.
- **Decision 18 as built.** The hook refuses `import ctypes`/`_ctypes`/`cffi`/`_cffi_backend`, every `ctypes.*` event, and an extension module whose file lies outside sysconfig's stdlib/platstdlib/purelib/platlib (read once at init), once any thread is confined. PC-07 builds its own extension module against the embedded interpreter's headers: copying a stdlib module was a broken probe here (this interpreter's `zlib` reloads from its install whatever `sys.path` says).
- **Decision 23 and A269.** The hook asks `filesystemGateDenial()` before the path, and refuses `/proc/<id>/mem` and `environ` by path, with or without Landlock.
- **L9 inside naab-lang** (observed, ABI 7, root and `nobody`): `signal.signal` raises ValueError on the partner (PC-10); an `atexit` handler never runs (PC-19); `os.register_at_fork` handlers run for a fork Python makes, on the confined thread, and not when NAAb forks (PC-20/PC-20c); an object NAAb cannot convert is released on the partner, its finalizer running there (PC-09). **Not contained, A272:** code one block registers (a `gc` callback) runs on whichever confined thread triggers it, under that thread's rules, so a function granted no FS_WRITE had a write made for it (PC-21, with and without Landlock). No unconfined thread runs Python under enforce with Landlock, so this is a lost narrowing, not an escape from every domain.
- **What the plan predicted and the build did not show.** The confined thread did not end the `shutil.rmtree` refusal under `allowed_paths` (HF-P2): the hook still refuses it first. `os.stat`/`access` still read a blocked file's metadata (PC-18s): Landlock has no right for them. `mkfifo` in a blocked directory is refused by the OS (PC-18).
- **Evidence.** `tests/security/test_python_confinement.sh`, 53 arms, every Landlock arm beside a control under `tools/oscage/no_landlock.py`: 53 PASS as root (49 PASS as `nobody` before PC-22/PC-23 were added; ABI 7, observed); against master `410c9360`'s build 26 of the 53 arms FAIL, every control passes, and the pinned PC-21/PC-21n fail there only on their precondition (the in-function write is not refused, which is A270). Kill table of 11 mutants, each built and the suite run: each turned its predicted arms red, plus later arms whose precondition it breaks (M1 15 arms; M5 also PC-21n; M8 also PC-08c and PC-21) -- observed, in the header. M12 and M13, added with PC-22/PC-23, turned exactly those arms red. `test_python_hook_metadata.sh` HF-P1 now measures the dir_fd open refused, HF-P1n keeps it pinned without Landlock; `test_contra013_reach.sh` CT-07/CT-07L measure CONTRA-013's two texts.
- **Suites decisions 19 and 23 changed** (found by the whole suite in parallel: 18 of 490 units failed, observed). In each case the suite's setup had relied on what the PR closes; no assertion was loosened.
  - **20 reload suites** asked for their config swap with a Python write of marker files beside govern.json, which the confined thread cannot create. They read NO_RELOAD on every arm. They now write in `.swapq/`, as shell blocks already did (`tests/helpers/config_swap.sh`).
  - **`test_relative_new_path.sh` RN-02** (a bare new name written from Python) now runs without Landlock, where the hook alone decides. **RN-02L** pins decision 19 itself: refused beside govern.json, red on master's build, with RN-02Lc, a new file in a subdirectory, as its control.
  - **`test_nonformation_proof.sh`** writes its side effect in `fx/`, so B-02 and E-02 cannot pass on Landlock's refusal instead of the gate they name.
  - **`test_agent_harness_example.sh` AH-21c** wrote from `analyze_sources`, a function the harness grants no file action. Decision 23 refuses that write. AH-21 and AH-21c now grant the function FS_WRITE, so the path is their only difference. **AH-21f** is the same write without the grant: refused, and red on master's build.
  - **`test_function_capability_ratchet.sh` FR-11/FR-12** give `main` the same FS_WRITE entry on both sides. Without it, a `level: hard` top level with only FS_READ could not ask for the swap.
  - **Seven more read SKIP while their suite stayed green**, found by comparing each unit's skip count with master's run (`parallel.py`, 4 jobs, one run each, observed 2026-12-06: 254 skip markers on the branch against 189). Each control wrote its marker, or a file its manifest or allowlist named, beside `govern.json` from Python, so the arms behind it read UNMEASURABLE. Each now writes under a subdirectory, and no assertion was loosened. `test_refusals_enforced.sh` (RE-00's codegen and RE-36c's markers, 19 arms) writes under `o/`. `test_capability_manifest.sh` MF-13c/MF-13 and `test_capability_list_ratchet.sh` FP-02/FP-03 now list the `.swapq/` directory instead of its three files: those files do not exist when the run starts, and an allowed path that does not exist at compile time gets no rule. `test_entry_point_parity.sh` writes under `out/`; with EP-04 executing on both doors again, EP-02's "both refused" has its control back. Two arms keep the hook measured on its own with a no-Landlock twin: `test_guidance.sh` G-09e/G-09en and `tests/mcp/mcp_stdio_arms.py` MC-06s/MC-06sn, whose server runs under `no_landlock.py`; the filter is inherited by its workers, so a Python write beside govern.json lands there and is refused under the plain server (observed). `test_env_file_bypass.sh` py_open had no control left, because decision 21 refuses exactly what that control did (open `/proc/self/environ` with no env policy). Its control is now `file.read` of the same file under the same config, and the arm asserts the Python open refused with no env policy and under `blocked_read`, both with Landlock and without it. Both arms are red on master's build.
  - **Two more failed only on CI** (`297c9fbc`, all three Linux jobs). `test_python_confinement.sh` PC-05/PC-05n/PC-05c called `_posixsubprocess.fork_exec` with 3.13's 23 arguments; CI embeds CPython 3.14.4, whose `fork_exec` takes 22 (no `allow_vfork`, read from CPython's 3.14 clinic file). The call raised `TypeError` before any fork, so the arms read FAIL with nothing about exec measured. The probe now builds the call by name from the interpreter's own `__text_signature__`, and a probe that raises reads UNMEASURABLE. `test_all_sinks_comprehensive.naab` Test 9 created `test_append.txt` in the working directory, the repository root, where the config's audit trail lands. Locally it passed only because an earlier run had left the file there, and appending to an existing file needs no create right. With the file moved aside the old program fails here as on CI (observed). Tests 5, 7 and 9 now write in the temp directory.
  - **A274, found the same way and not caused by this PR:** `test_telemetry_forward.sh` FW-04 fails under CPU contention on master's build too. A final drain that posts a batch itself loses it without the loss line.
- **What the reports say.** The load line, decision 3's notice, the dashboard's `| OS:` and `RunStart`'s `confinement` used to appear only where a separate-process language can run. So a shell-off project that allows Python -- `naab-lang init`'s profile -- reported nothing while its Python blocks were confined, and could not create a file beside govern.json. They now appear where embedded Python can run too (`embeddedPythonReachable()`), and name embedded Python blocks (PC-23/PC-23n).
- **`required` and Python.** The startup refusal (exit 4) still counts separate-process languages only (OC-09d), so a Python-only project without Landlock starts, and each Python block is refused when it runs: not run, and the message says why (PC-22). That refusal is the block's error, catchable as PR 3's refusal of a child that cannot be confined is, and not recorded through `enforce()`. Whether `required` should refuse such a project at startup is the owner's call.
- **ThreadSanitizer.** CI's job on the first push (`09d3c601`) reported a data race in `PyExecutorAdapter::getRuntimeVersion()`: an unguarded cache in the one registry adapter, written by two `async fn` threads. The code is unchanged here and master's job is clean, so the partners most likely changed the timing enough for TSan to see it (screened). It is now under a lock. A two-thread unit test (`PolyglotAsyncTest.PyAdapterRuntimeVersionFromTwoThreads`, in the job's filter) reports it under GCC's ThreadSanitizer without the lock in 3 of 3 runs, and nothing with it (observed). Under that build `test_python_confinement.sh` passes 49 of 49 with no data race; its 3 reports are A275, a lock-order inversion that predates this PR, which is why the suite is not in `tests/tsan/suites.txt`.
- **A261** is in `ci.yml`: the non-root job reads the runner's Rust toolchain and fails when PM-02 leaves any cell unmeasured. Unmeasured until that job runs.

### PR 5 -- process groups for the program's children (A251)

**Measured before building (observed, `21ee00bd`, root, Landlock ABI 7, one run each, each beside a left-alone control that writes its marker):** A251's three cases reproduce -- a shell child's `sh -c "sleep 3; touch out/m"` under `--timeout 1` (exit 1), under `limits.timeout.per_block: 1` (exit 3, `REFUSED`) and a PHP `exec()` under `--timeout 1` (exit 1) each wrote its marker about 3 s after naab-lang exited. A252's signal case reproduces: SIGTERM and SIGHUP end naab-lang at once and the shell's child writes its marker afterwards. SIGINT stops nothing (decision 28). Review 5's premise holds: under a pty, a child in its own group that reads the terminal is stopped (state T), while the same child in naab-lang's group waits on the read. Review 4's premise holds (decision 29).

- **The plan:**
  - the child calls `setpgid(0,0)`, and the parent too;
  - every kill becomes a group kill: the V-RT-003 timeout, the persistent executor's deadline, `stop()`;
  - SIGINT, SIGTERM and SIGHUP handlers kill the registered groups, then re-raise.
- **Review 4: MCP and REST cleanup (verified by the review).** Workers are their own group and the server SIGKILLs `-pid`. Children moved into their own groups survive that, and SIGKILL cannot be forwarded. In worker mode, keep children in the worker's group or make the server a subreaper, and add an MCP arm.
- **Review 5: a terminal.** A child in its own group that reads the terminal (`read -s`, `stty`, a sudo or ssh prompt) gets SIGTTIN or SIGTTOU and stops; CI has no tty. Do not `setpgid` when stdin is a tty in the foreground group, and add an arm run under a pty.
- **Review 6: signals (inferred by the review, not measured).**
  - **CPython:** `Py_Initialize()` installs its own SIGINT handler at startup, so today's build probably does not die on Ctrl-C outside Python. Measure that first.
  - **Installing:** install only over a default disposition, as `coverage_exit.c` does. Background jobs have SIGINT ignored, and nohup ignores SIGHUP.
  - **Forks and reaping:** block signals across fork and reset them in the child. Deregister and kill a group before reaping it, because pgids are reused.
  - **Displacement:** a block's `signal.signal()` replaces the handler.

**As built (2026-12-06).** The one helper is `include/naab/child_groups.h` (`src/runtime/child_groups.cpp`); the one-shot spawn and the persistent executor are its only users.

- **Groups.** `childgroups::Spawn` decides before `fork()` and reserves a slot in a lock-free registry (256 slots). It decides against a group of its own in three cases: a worker (decision 29), naab-lang in its terminal's foreground (Review 5), or a full registry. The child calls `setpgid(0,0)`, and so does the parent, whichever runs first.
- **Kills.**
  - Every kill goes to the group: the V-RT-003 timeout, ECHILD, the persistent executor's deadline, `stop()`, and its destructor.
  - Since `stop()` sends SIGTERM to the group, a policy restart of the persistent child also ends the jobs the old child left. Before, they were reparented.
- **Reaping** (decision 30). `pollChild()` looks with `waitid(WNOWAIT)`, takes the group out of the registry, then reaps.
- **Signals** (decision 28).
  - `recordStartupDispositions()` runs before `initialize_executors()`, so it sees SIGINT before CPython takes it.
  - `installRunHandlers()` runs in `naab-lang run` once the file name is accepted. It skips a signal that was ignored at startup.
  - The handler SIGKILLs every registered group, puts back the disposition naab-lang started with, and raises the signal again.
  - SIGINT, SIGTERM and SIGHUP are blocked on the forking thread across `fork()`. The child resets the ones naab-lang handles before exec.
- **Workers** (decision 29). `runWorker()` passes `--server-worker`, which is in the pre-scan and the run loop (FP-S).
- **Measured** (observed; the branch build and master `21ee00bd`, root, one run each, `tests/security/test_child_process_groups.sh`):
  - On master: PG-01..PG-07 and PG-12 fail, 9 arms with PG-03p (PHP).
  - On the branch: all pass.
  - PG-08..PG-11 and PG-13 pass on both. They pin what must not change: an ignored SIGINT, decision 30, decision 29, the terminal, and children starting with the three signals unblocked.
  - Kill table: 10 mutants, each killed (in the suite's header).
- **Not covered, stated in CLAUDE.md:**
  - `--server-worker` typed by hand reverts to the one-pid kill. It opens no more than A252's open normal-exit case already allows.
  - Children a `<<python>>` block starts itself are not registered.
  - A signal handled on another thread between a fork and its registration misses that child.
  - A block's `signal.signal()` in audit or off mode, on the main thread, displaces the handler.
  - Windows is unchanged.

### PR 6 -- what Bundles 23 and 24 left open (scope by the owner, 2026-12-06)

PR 5 merged as `b04b6fe9` (#419). PR 6 closes the records found while building Bundles 23 and 24, by decisions 31-35:

- **Bundle 24's six:** A275 (lock order), A274 (a final drain's loss reported), A277 (children start with SIGPIPE and SIGXFSZ at their defaults), A276 (a failed statement-mode `.exec()` raises), A273 (decision 32), A272 (decision 31).
- **Bundle 23's two:** A266 (decision 33), A268 (decision 34).
- **Smaller:** A258, A253, A248 (b)-(d).

Each is reproduced on master before it is fixed, and each fix has an arm that fails on master beside a control.

**As built (2026-12-07).** One commit per record, in the order the records were taken (`git log b04b6fe9..`). What each changed, and its evidence (observed in this container, root, Landlock ABI 7, unless said otherwise):

- **A277** (`ae6d97f0`): `Spawn::inChild()` resets SIGPIPE and SIGXFSZ unless naab-lang started with them ignored (`restoreStartupSignals()`; hooks, guidance command/MCP sources, the server worker and the package manager's tar too). `test_child_process_groups.sh` PG-14..PG-16.
- **A274** (`830b1ca5`): a batch the forwarder's worker never took is posted by the final drain, and its loss is reported (`Shutdown drain: N events not forwarded (the webhook did not accept them)`). `test_telemetry_forward.sh` FW-05/FW-06.
- **A276** (`4ebd9460`): a runtime `.exec()` the engines read as a statement raises when `execute()` returns false (`runtime::statementExecFailure()`), so a DETECT confinement refusal there is no longer recorded and swallowed. `tests/vm/test_statement_exec_failure.sh`.
- **A273** (`be05c4cd`, decision 32): one block at a time, process-wide (`BlockTurn`); a waiter answers to its time limit; the stdout capture objects are held in C. `tests/vm/test_python_block_turns.sh` (SB-01, SB-01s, SB-02 red on master).
- **A275** (`f80c0141`): each end-of-run audit snapshots under `audit_data_mutex_` alone. TSan: 3 reports on master, 0 on the branch; `tests/tsan/suites.txt` gains the Python confinement suite.
- **A272** (`6448fd2a`, decision 31): `notePythonScope()`, `underEveryPythonScope()`, `needs.every_python_scope`; the hook's gate, path and runtime-read judgments and the confined thread's ruleset refuse when any noted scope does. `test_python_confinement.sh` PC-21* (13 subject arms red on master; mutants K1-K6, K5 killed by PC-21q).
- **A266** (`1487fd30`, decision 33): a stage's `validates`; `recordValidationOnHandle()` shared with `agent.record_validation()`. `test_shapes.sh` SH-23..SH-24, mutants V1-V7 killed. The example (`5138ea17`) records 3 validations per stub run, and S22 charges a failed step (AHS-14).
- **A268** (`85e5ed23`, `5138ea17`, decision 34, recall half): both examples fail a step that misses a planted defect in a file its goal names. AH-27 (red on master's example), AHS-18; mutants K15, K15b, K16.
- **A258** (`cf59bbbe`): the V-GOV-006 suite rewritten to reach the `shell_exec` sink (G-00..G-04); T2 kills it where the old suite passed.
- **A253, A248 (b)-(d)** (`3ef3a774`): the protection map run as root in Build & Test; TL-15/TL-15c (a chain), TL-16/TL-16c/TL-16n (a shell block and the TLS key, with and without Landlock), `tests/api/https_smoke.sh` on the macOS and MSVC jobs. Their first CI runs are this PR's.

- **CI follow-ups, found by this PR's own CI** (`509ce8a2`..`d72dca21`): PG-14/PG-15 measured the runner's start (GitHub's runners start the suite with SIGPIPE ignored), and now start naab-lang through a wrapper (PG-14w; kill line G11). The MSVC job's first https_smoke runs failed, and the script's new diagnostics found the job was not building with MSVC (A279): both Windows MSVC workflows now find Visual Studio with vswhere and check the binary's imports, and `safe_math.h`, the one MSVC compile error, has portable overflow checks. On MSVC 19.52, HS-01..HS-03 pass.

Not built, and returned to the owner: decision 34's evidence half (above). Still the owner's: A278, A248 (a), and A279's release-zip DLLs.

## Not covered by Bundle 24, by design

These are stated in the records, not left implied:

- macOS and Windows: no Landlock; `required` refuses there.
- Host lists and UDP: Landlock has no rule for them.
- In-process native code: C++ `BLOCK_LIBRARY` `dlopen`, and Rust FFI.
- SIGKILL of naab-lang, and a background job left at a normal exit (A252).
