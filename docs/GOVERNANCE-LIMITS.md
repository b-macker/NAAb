# What Governance Does Not Catch

NAAb checks what a program says before it runs, what it does while it runs, and, on Linux, asks the operating system to hold it to the file rules. None of that is complete. This page lists what is known to get through, so you can decide what else a project needs.

Two pages go deeper: [which layer stops what](protection-map.md), measured per language and sandbox level, and the [open findings](open-investigations.md).

---

## 1. Taint Tracking

Taint follows data through assignments, joins, lists, dictionaries, function calls, callbacks, `async` functions and imported modules.

- **It trusts your sanitizers.** A function whose name matches `sanitizers` clears the mark, whatever it does inside. `sanitize_name(x) { return x }` clears it too, unless a check for empty functions catches it.
- **It needs its sources named.** Only what a block or a runtime's `.exec()` hands back is marked without being listed.
- **It does not refuse on control.** `if secret == "a" { send("a") }` tells the outside something about the secret without passing it. `naab-gov taint FILE` reports such flows. A run does not refuse them.
- **It ends at another language.** What a block does with a value inside itself is not followed. Name the language as a sink (`python_exec`, `shell_exec` and so on) to keep marked data out of its blocks and out of the code given to `.exec()`.

**Test:** `tests/governance_v4/test_taint_semantics.sh`

---

## 2. Polyglot Blocks

### 2.1 What Holds a Block

| Language | Files | Network | Starting programs |
|---|---|---|---|
| JavaScript, SQL | Cannot reach any | Cannot | Cannot |
| Python | Held by checks inside Python, and by the operating system on Linux | Held by checks inside Python, and TCP by the operating system on Linux | The same |
| All others, on Linux with Landlock | Held by the operating system | TCP on or off, and ports. Not host names, not UDP. | Need the shell enabled |
| All others, on macOS, Windows or an older Linux | **Not held** once the language is allowed to run | **Not held** | Need the shell enabled |

This applies under `"mode": "enforce"`. `audit` and `off` hold nothing.

The checks inside Python can be avoided by a block that sets out to, for example through `ctypes`. On Linux, the operating system still holds it.

The Python row is for Python inside NAAb. Where it is a separate program ([INSTALL.md](../INSTALL.md#python-blocks) says when), its blocks are refused on Linux and macOS, except on Linux with Landlock at sandbox level `elevated` or `unrestricted` with no network rules and no blocked imports. There the operating system holds the files, but such a block can still change a protected file's permissions, owner and times. On Windows Python is in the last row.

The last row is the largest gap on this page. Where it applies, turn the shell off: that refuses every language that runs as a separate program. `"security": {"os_confinement": "required"}` refuses to run at all where the operating system cannot help.

**Test:** `tests/self-audit/test_protection_map.sh`, `tests/security/test_os_confinement.sh`, `tests/vm/test_python_loading.sh`

### 2.2 What Remains on Linux

Even with the operating system's help, a block in another language can change a protected file's permissions or times, reach a protected file through a hard link that existed before the run, read a file's size and times, and send UDP, which includes DNS lookups.

### 2.3 Python Blocks Share One Interpreter

A variable, an import or a replaced function in one `<<python>>` block is there in the next. Blocks run one at a time, also when several `async` functions start them.

Code a block leaves behind, such as a replaced function, runs later under whichever block triggers it. NAAb therefore holds every Python block to the narrowest function scope and agent role that any earlier Python block ran under. A block in a wider scope can be refused something because a narrower one ran first.

**Test:** `tests/vm/test_python_block_turns.sh`, `tests/security/test_python_confinement.sh`

---

## 3. Checks on Code Read Text

The checks in `code_quality`, `restrictions` and `custom_rules` compare text. They find code that is written plainly. They miss a call whose name is put together while the program runs, and they sometimes refuse text that only mentions a pattern.

They are there for mistakes and shortcuts. What holds an unwilling program is section 2.

The secret check knows the forms in which keys and passwords are usually written. A value that is split up with spaces, spelled out in words or described ("the name of my dog and 1987") passes, and so does one that stands more than a line below its name, in a file, in a question and in a model's answer.

A file a program imports gets the checks for secrets, personal data, placeholders and unfinished code. It does not get the checks that judge how much a function does, unless the same code was refused in an earlier run.

---

## 4. Declared Types

A declared type is checked when a variable is declared, a function is called or returns, and a struct is built. Assigning another type to the variable later is not checked. The items of a `list<int>` are not checked.

---

## 5. Configuration

### 5.1 A Change During a Run Can Only Tighten

A changed `govern.json`, or a changed file it inherits from, is read again before the next polyglot block and each agent message. A change that loosens anything is refused as a whole, and the run keeps its rules.

### 5.2 No Prompt in a Governed Project

The interactive prompt loads no `govern.json`. It refuses to start beside one that is enforced or audited.

### 5.3 Ban Lists Read Text

`banned_functions`, `banned_commands`, `capabilities.shell.blocked_commands` and the other ban lists compare a block's text, in every fixed spelling its language reads as the same name. A name that depends on a value is not seen: `rm$EMPTY`, or a command built from two variables.

**Test:** `tests/governance_v4/test_ban_spellings.sh`

### 5.4 The File Rules Hold for the File, Not for Its Name

A path in a rule holds for every name the system has for that file: a link, other letters where the disk takes them for the same (Windows, most Macs, and on Linux a USB stick, a Windows drive under WSL or `/sdcard` on Android), a dot at the end and the short name (`PLAN-F~1.TXT`) where the disk knows them, and on Windows the `\\?\` form and your own folder reached through the network (`\\localhost\C$\work`). A file that is not there yet is held the same way.

A second name made on the disk (a hard link) is still a second file to `allowed_paths` and `blocked_paths`. `"reject_hardlinks": true` under `capabilities.filesystem` refuses to read a file that has one.

On a Mac and on Linux, a rule for a file that is not there yet takes only the letters A to Z for the same in both sizes. On Linux NAAb learns from the names in a folder whether it does so, so on a stick or share with nothing on it a rule for a file to come holds for the spelling it has.

**Test:** `tests/security/test_one_file_many_names.sh`

### 5.5 A Rule Names Files, Not Kinds of Files

There is no rule for a file ending, and none for the beginning of a variable's name, except `blocked_subprocess_prefixes`, which covers the programs NAAb starts and not the program itself. A `*`, a `?`, a `~/`, a variable such as `$HOME/` or `%USERPROFILE%` at the start, and a space before or after the name are refused in a list of paths or variables when `govern.json` is read (exit 4), because such a line would cover nothing. A name that is only misspelt is not noticed, nor are `[abc]`, `{a,b}`, `$id/` and `~ann/`: files and folders can be called that.

**Test:** `tests/governance_v4/test_names_not_patterns.sh`

### 5.6 The Override Covers Every Soft Rule

`--governance-override` lifts all soft rules at once. To accept one finding, change that rule's level instead. `"governance": {"require_override_reason": true}` makes a run say why it overrides.

### 5.7 Another Copy of NAAb Reads Another Policy

NAAb finds `govern.json` from the program's own directory. A program that may start other programs can write a `.naab` file somewhere else and run it there under no policy. On Linux, the operating system's file rules still hold it. Turning the shell off prevents it. Blocking the command `naab-lang` does not, because the program can be copied under another name.

---

## 6. Signatures

A signature is checked against the trusted keys on the machine. A machine without a trusted key only warns. Keys in `/etc/naab/trusted-keys` (Linux and macOS, owned by root) cannot be avoided by changing `HOME`. A user's own key directory can.

The run record is a chain of hashes. Without a key in `telemetry.tamper_evidence.hmac_key_env`, someone who can edit the file can rebuild the chain.

---

## 7. Configuration Keys That Do Not Enforce What Their Name Suggests

Every key below loads without complaint, survives validation, and in several
cases ships in `govern-template.json` or is written by `naab governance init`.
None of them does what an operator would reasonably expect. They are listed here
because the failure mode is silent: the config is accepted, so there is nothing
to notice.

Two keys with this shape (`limits.code.max_functions`, `limits.code.max_variables`)
were **deleted** rather than documented. The rest are kept because something real
sits behind them, or because the name expresses a constraint worth keeping.

### 7.1 Inert toggle, live protection

The protection works. The key does not control it. Setting it to `false`
disables nothing.

| key | what actually protects you | where |
|---|---|---|
| `trust_policy.check_revocation` | revoked keys are skipped **unconditionally** | `trust_store.cpp`, which never reads governance config |
| `trust_policy.check_key_expiry` | expired keys skipped unconditionally | same |
| `limits.memory.total_mb`, `per_block_mb` | a child process's private memory, through `RLIMIT_DATA`; not on a Mac, which refuses such a limit (A405) | `runtime.memory_limit` (512 MB when unset). Step 3 (2026-11-16): `per_block_mb` is warned at load and out of the template. **`total_mb` works since 2026-11-18** (A175): it caps that budget and never raises it (`run_limits.h`) |
| `limits.execution.parallel_blocks` | concurrency capped | a hardcoded `ThreadPool(2)` |
| `limits.data.input_size` | source size capped at 100 MB | `limits::checkStringSize` at `lexer.cpp`. Warned at load and out of the template since step 3 |
| `limits.timeout.per_block` | **enforced since 2026-11-14** (A2): a block past it is refused at HARD | `underBlockTimeLimit()`; no longer an inert toggle |

Because these protections are unconditional, wiring the toggles would only ever
permit **weakening** — which is why they have been left alone.

### 7.2 Redundant with a key that works

| key | use this instead |
|---|---|
| `limits.execution.total_executions` | `limits.execution.polyglot_blocks` — live, and already counts polyglot *and* codegen executions across both engines. Warned at load and out of the template since step 3 |

### 7.3 Accepted, enforced by nothing, nothing else covering it

| key | note |
|---|---|
| `limits.data.string_length` | governance reader has no call sites. Runtime string *growth* is capped separately by `MAX_STRING_LENGTH` in the VM's concat path, so this is not unbounded — but the key does not control it |
| `limits.timeout.total_polyglot` | **enforced since 2026-11-18** (A175): every block's time is charged to the run, and the block that would cross the total is interrupted when the time left runs out and refused at HARD (`underBlockTimeLimit()`, at the sites the per-block limit wraps; the tree-walker's parallel group, audit and off only, is not charged) |
| `limits.rate.cooldown_on_limit_ms` | ships with a plausible default of `100` for behaviour that does not exist. The live rate limiters **throw** on breach rather than throttling, and `RateLimiter` has no field a cooldown could occupy. Out of the template since step 3 |
| `limits.code.max_total_polyglot_lines` | **enforced since 2026-11-18** (A175): the program-wide total, each distinct block counted once, refused at HARD where it is crossed |
| `limits.code.max_nesting_depth` | parse depth is capped by `MAX_PARSE_DEPTH`; this key does not control it |
| `requirements.error_handling.require_try_catch`, `require_catch_body` | the check runs off a different field; these two sub-options are read nowhere |
| `restrictions.code_injection.block_ldap_injection`, `block_template_injection`, `block_xpath_injection` | no matching pattern exists anywhere in the engine. Warned at load and out of the template since step 3 |

### 7.4 Hardcoded safety constants that are defined and never used

`include/naab/limits.h` declares ten compile-time bounds. Four are enforced
(`MAX_ARRAY_SIZE`, `MAX_INPUT_STRING`, `MAX_POLYGLOT_BLOCK_SIZE`,
`MAX_STRING_LENGTH`), two more are enforced directly (`MAX_PARSE_DEPTH`,
`MAX_CALL_STACK_DEPTH`), and **four are referenced by nothing**:

    MAX_DICT_SIZE     (1,000,000 entries)  -- its guard has no callers. Note the
                                             GOVERNANCE dict limit is now wired;
                                             this hardcoded ceiling is separate
                                             and still unused. Wiring it would be
                                             a tightening with no opt-out, since
                                             dict literals are bounded today by
                                             MAX_ARRAY_SIZE at 10x this value.
    MAX_FILE_SIZE     (10 MB)              -- its guard has no callers
    MAX_AST_NODES     (1,000,000)
    MAX_LINE_LENGTH   (10,000)

These are not configuration, so no operator sets them expecting protection — but
they read as a defence-in-depth layer that is, in these four cases, absent.

### 7.5 Two config-shape traps

**An `enabled: false` inside a check's object does not disable it.** For checks
enabled by the *presence* of their block, the inner flag is not read, so
`{"enabled": false}` turns the check **on** — for `code_quality.no_secrets` that
means an uncatchable exit-3 block. The value is deliberately not honoured
(honouring it would silently disable checks that enforce today), but the engine
now warns. **To leave such a check off, omit its block entirely.**

**An unrecognised `level` silently disables.** Only `hard`, `soft`, `advisory`,
`detect` and `approval_required` are recognised; anything else — `"off"`,
`"none"`, or a typo, and the comparison is case-sensitive so `"HARD"` counts —
disables the check. The engine now warns and lists the valid values.

### 7.6 One behaviour worth knowing

`--timeout` used to combine with the govern.json global timeout through
`std::max`, so the flag could extend a governance timeout. Since A79 a
configured limit caps the flag (`applyConfiguredRunLimits()`,
`include/naab/run_limits.h`): the flag can shorten the run's time, never
lengthen it, like every other governance limit.

## 8. What a Restart Forgets

The engine's judgement of a run lives in the process. A restarted process
starts with none of it (B1, the owner's decision of 2026-11-20: documented as
a boundary, not persisted -- persisting it raises scope, expiry and
tamper-evidence questions one run cannot answer).

### Kept only in memory, so a restart resets it

- **The governance level** (`governance_level_`: normal, elevated, high,
  critical) and the de-escalation counter. Observed in a live run: one segment
  ended `elevated` and the next process began `normal`.
- **Advisory escalation counts** (`advisory_escalation`, keyed by rule name),
  the quarantine streak, the challenge-failure streak and every standing lease.
- **Each agent handle's drift state**: coherence, baselines, the signals'
  histories. Handles do not outlive the process.
- **Run budgets** (`agent_dispatch.hard_stop`: calls, tokens, time) and the
  rate limiters, which are per run by definition.
- **The evidence epoch** and the pulse verdict.

### Kept on disk, so a restart continues it

- The telemetry and audit chains: each run's first event commits to the file's
  last one (`RunStart`), so a deleted or edited run between two others breaks
  the chain (`--verify-telemetry-chain`, `naab-verify-audit`).
- Recorded output baselines, the scoring calibration file, the governance
  baseline and the agent review cache.

### What follows

A system that restarts its NAAb process between steps gets a fresh level and
fresh counts each time: escalation cannot accumulate across processes, and a
long-lived workflow that wants scrutiny to carry over has to keep its own
record (the chained telemetry is the place to read it from) and set the
stricter configuration itself -- an environment that raises levels
(`--env`) or a stricter govern.json for the next process.
