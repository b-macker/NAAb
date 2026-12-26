# Chapter 21: Governance Reference

`govern.json` says what a project's programs may do. NAAb looks for it in the program's directory and then in each directory above it, and applies it to every run.

This chapter covers the settings most projects use. [`govern-template.json`](../../govern-template.json) holds every setting with its default and a comment, and the [configuration builder](https://b-macker.github.io/NAAb/governance.html) writes a file for you.

## 21.1 Starting

```bash
naab-lang init
```

This creates a standard `govern.json`. `--governance-preset` picks another: `relaxed`, `standard`, `strict` or `paranoid`. A file can also start small:

```json
{
  "version": "5.0",
  "mode": "enforce",
  "languages": { "allowed": ["python", "sql"] },
  "code_quality": {
    "no_secrets": "hard",
    "no_incomplete_logic": "soft"
  }
}
```

A key NAAb does not know, or one that has no effect, is reported when the file loads. Read those lines: a misspelled setting protects nothing.

### Modes

| `mode` | What happens |
|---|---|
| `enforce` | Rules are applied. The sandbox is on. |
| `audit` | Rules are checked and recorded, and nothing is stopped |
| `off` | Nothing is checked |

### Levels

| Level | What happens when a rule is broken |
|---|---|
| `hard` | The program ends, exit code 3. Nothing can lift it. |
| `soft` | The program ends, exit code 3, unless the run was started with `--governance-override` |
| `detect` | The step is refused, and the program can catch the error |
| `advisory` | A warning. The program goes on. |

Most rules take their level as a word, `"no_secrets": "hard"`, or as an object with more settings, `"no_secrets": {"level": "hard"}`.

### Changing a Running Program's Rules

An edit of `govern.json` is picked up before the next agent message or polyglot block, but only when it makes the rules stricter. An edit that loosens anything is refused, and the run keeps its rules. `naab-gov ratchet OLD NEW` tells you beforehand, and `naab-gov diff OLD NEW` lists what an edit changes.

## 21.2 What a Program May Reach

```json
{
  "languages": {
    "allowed": ["python", "javascript"],
    "per_language": {
      "python": {
        "timeout": 15,
        "max_lines": 100,
        "banned_functions": ["eval(", "exec("],
        "imports": { "mode": "blocklist", "blocked": ["subprocess", "ctypes"] }
      }
    }
  },
  "capabilities": {
    "network": { "enabled": true, "allowed_hosts": ["api.example.com"], "allowed_ports": [443] },
    "filesystem": { "mode": "write", "allowed_paths": ["./data"], "blocked_paths": ["./data/private"] },
    "shell": { "enabled": false },
    "env_vars": { "blocked_read": ["AWS_SECRET_ACCESS_KEY"] }
  },
  "security": { "sandbox_level": "standard" }
}
```

*   `filesystem.mode` is `none`, `read` or `write`. When an allowed and a blocked path both match, the longer one wins.
*   `shell.enabled: false` also refuses every language that runs as a separate program, because such a program could start others.
*   A variable in `blocked_read` is withheld from polyglot blocks too.
*   `allowed_hosts` binds NAAb's own `http` module and Python's sockets. A program started by a shell block is outside it.
*   `naab-lang init` writes `shell` on, for Python and shell blocks. The `standard` sandbox still refuses to start a shell until you set `security.sandbox_level` to `elevated`.

A single function can be held to less than the program:

```json
{
  "capabilities": {
    "functions": {
      "level": "hard",
      "default": { "allowed_actions": [] },
      "main": { "allowed_actions": ["FS_READ", "FS_WRITE"] },
      "load_config": { "allowed_actions": ["FS_READ"] }
    }
  }
}
```

A function may do what it and everything that called it are all allowed to do. The actions are `FS_READ`, `FS_WRITE`, `NET_CONNECT`, `SHELL_EXEC`, `ENV_READ`, `ENV_WRITE` and `AGENT_SEND`.

## 21.3 Limits

```json
{
  "limits": {
    "timeout": { "global": 30, "per_block": 10 },
    "execution": { "call_depth": 200, "polyglot_blocks": 50 },
    "data": { "array_size": 100000 },
    "code": { "max_lines_per_block": 200 },
    "rate": { "max_stdlib_calls_per_second": 5000 }
  },
  "runtime": { "memory_limit": 512 }
}
```

A limit on the command line can only be stricter than these.

## 21.4 Checks on Code

These read the program and its blocks before they run. A check that is not listed is off.

| `code_quality` | Refuses |
|---|---|
| `no_secrets` | API keys, passwords and tokens in code, prompts and tool results. What a model writes is checked even without this. |
| `no_pii` | Social security numbers, card numbers, email addresses |
| `no_placeholders` | TODO, FIXME, STUB |
| `no_oversimplification` | Functions that do nothing: an empty body, a bare `return True` |
| `no_incomplete_logic` | Swallowed errors, "not implemented", branches without a result |
| `no_hallucinated_apis` | Calls from one language written in another, functions that do not exist |
| `no_hardcoded_results`, `no_mock_data`, `no_simulation_markers` | Made-up results |
| `no_sql_injection` | SQL built from pieces of text |
| `no_unsafe_deserialization` | `pickle.loads`, `yaml.load` and similar |
| `no_debug_artifacts`, `no_dead_code`, `no_temporary_code`, `no_apologetic_language` | Leftovers |
| `no_hardcoded_urls`, `no_hardcoded_ips` | Addresses in code |
| `max_complexity`, `complexity_floor` | Code that is too large, or too simple for what its name promises |

| `restrictions` | Refuses |
|---|---|
| `dangerous_calls` | `os.system`, `eval` and similar |
| `code_injection`, `shell_injection` | Code or commands built from text |
| `privilege_escalation` | `sudo`, `setuid` |
| `data_exfiltration`, `vcs_secret_extraction` | Sending data out, reading keys from version control |
| `obfuscation` | Code hidden in encoded text |
| `resource_abuse`, `information_disclosure` | Fork bombs, process listings |
| `imports` | The modules you list |
| `crypto` | Weak algorithms |

All of these compare text. They find what is written plainly, and miss what a program assembles while it runs. Capabilities and the sandbox are the protection. These checks are for mistakes and shortcuts.

Rules of your own are regular expressions:

```json
{
  "custom_rules": [
    {
      "id": "team-001",
      "name": "no_print_debugging",
      "pattern": "print\\(.*debug",
      "languages": ["python"],
      "message": "Remove debug output before committing",
      "level": "soft"
    }
  ]
}
```

A pattern that does not compile stops the file from loading.

## 21.5 Contracts

A contract says what a named function must do. [Chapter 14](chapter14.md#146-contracts) shows one.

| Key | Meaning |
|---|---|
| `requires`, `ensures` | Expressions that must be true when the function starts and when it returns |
| `must_produce` | Arguments and the exact result they must give |
| `must_call` | Functions its body must call |
| `must_derive_from` | Parameters it must use |
| `return_type`, `return_one_of`, `return_not_null`, `return_min`, `return_max` | What it may return |

## 21.6 Taint

Taint tracking follows data from places you do not trust to places where it could do harm:

```json
{
  "taint_tracking": {
    "enabled": true,
    "level": "hard",
    "sources": ["env.get", "file.read", "polyglot_output"],
    "sinks": ["shell_exec", "file.write", "http."],
    "sanitizers": ["validate_", "sanitize_"]
  }
}
```

```naab
fn sanitize_name(text) {
    return text.replace("/", "").replace("..", "")
}

main {
    let name = env.get("REPORT_NAME", "weekly")     // untrusted
    let clean = sanitize_name(name)                 // trusted again
    print("report-" + clean)                        // Output: report-weekly
}
```

The mark survives joining, copying, lists, dictionaries, function calls and most library calls. It is lifted only by a function whose name matches `sanitizers`, so write those with care: NAAb does not check that they clean anything.

## 21.7 Agents

[Chapter 20](chapter20.md) covers the `agents` section. Three parts watch agents over time. All are off until you switch them on:

```json
{
  "behavioral_sequences": { "enabled": true },
  "context_drift": { "enabled": true },
  "circuit_breaker": { "enabled": true }
}
```

*   **`behavioral_sequences`** refuses the step that would complete a dangerous sequence, such as reading a key, encoding it and sending it out. 17 patterns are built in. `patterns` replaces them with your own.
*   **`context_drift`** gives each agent a score from 1.0 down to 0.0. Signals such as repeating itself, ignoring instructions or failing its tests lower it. It needs `behavioral_sequences`.
*   **`circuit_breaker`** raises the level of scrutiny as scores fall: it can question an agent, hold its replies, or stop it.

## 21.8 Signing

A signed `govern.json` cannot be edited unnoticed. [Chapter 13](chapter13.md#135-signing-the-policy) shows the commands. On Linux and macOS, a key in `/etc/naab/trusted-keys`, owned by root, is the only one that counts, whatever the user's environment says.

## 21.9 Records

```json
{
  "telemetry": {
    "enabled": true,
    "output_file": "telemetry.jsonl",
    "tamper_evidence": { "enabled": true }
  }
}
```

Each line holds the hash of the one before it, so a removed or edited line is found by:

```bash
naab-lang --verify-telemetry-chain telemetry.jsonl
naab-gov replay telemetry.jsonl
```

Without a key, someone who can edit the file can also rebuild the chain. `tamper_evidence.hmac_key_env` names the variable that holds one.

A run can also write reports for other tools: `--governance-report FILE` (JSON), `--governance-sarif FILE` (GitHub code scanning) and `--governance-junit FILE`. `naab-gov lint` takes `--sarif` and does not run the program:

```yaml
- run: naab-gov lint app.naab --sarif results.sarif
- uses: github/codeql-action/upload-sarif@v3
  if: always()
  with:
    sarif_file: results.sarif
```

NAAb remembers refusals between runs and shows what changed when one is repaired. `naab-gov history telemetry.jsonl` prints that memory.

## 21.10 Sharing Rules

`"extends": "../base-govern.json"` starts from another file. The child adds to it, and cannot loosen what the parent refuses. Its own limits, such as timeouts, are its own. The value is one path, as a string; a list is refused. So is `extends` in a config given as text (`naab-gov check --config-string`, `load_config_string()` in the language bindings), which has no folder to find the parent in: load that config by its path.

`environments` holds changes for one place, such as `production`, and `--env production` applies them. An environment can only make the file stricter.

`project_context.enabled` reads rules from the files your project already has: `CLAUDE.md`, `AGENTS.md`, `.cursorrules`, linter settings. [Writing rules NAAb reads](../writing-rules-naab-reads.md) shows which sentences become rules.

## 21.11 When Something Is Refused

The message names the rule and the line, says why the check exists, and shows a repaired example. For more:

```bash
naab-gov context rule:code_quality.no_secrets
```

If the rule is right, fix the code. If it is wrong for this project, change `govern.json`, sign it again, and let `naab-gov diff` show what the change allows. [What governance does not catch](../GOVERNANCE-LIMITS.md) lists the known gaps.
