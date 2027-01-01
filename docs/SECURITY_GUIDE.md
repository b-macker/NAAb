# Security Guide

**Version:** 2.0.5

How to hold a NAAb program to what you want it to do. For the short version, see the [security model](SECURITY.md). For what is known to get through, see [What governance does not catch](GOVERNANCE-LIMITS.md).

---

## 1. Two Settings

- **`govern.json`** is the project's policy. NAAb finds it beside the program or in a directory above, and applies it to every run. It names languages, files, hosts, environment variables, and what code may contain.
- **The sandbox level** is what the runtime allows at all. `security.sandbox_level` in `govern.json` sets it. With `"mode": "enforce"` and no level, it is `standard`.

A program is allowed something only when both allow it.

`--sandbox-level` on the command line can lower the level that `govern.json` gives. It cannot raise it. Without a `govern.json`, a run needs `--no-governance`, and its level is `unrestricted` unless you pass another.

---

## 2. Sandbox Levels

Measured on Linux with NAAb 2.0.3:

| | `restricted` | `standard` | `elevated` | `unrestricted` |
|---|:---:|:---:|:---:|:---:|
| Read and write files in the project | no | yes | yes | yes |
| Read and write files elsewhere | no | temporary directory only | yes | yes |
| Create a directory | no | yes | yes | yes |
| Delete a file | no | no | no | yes |
| Read and set environment variables | no | no | yes | yes |
| `process.run`, shell, Node and Ruby blocks | no | no | yes | yes |
| Python, JavaScript and SQL blocks | no | yes | yes | yes |
| Blocks in other languages | no | some | yes | yes |

"Some": at `standard` a block may not start another program or, for ordinary users, a thread. PHP, Rust, C++, Nim and Zig work that way. C#, Go and TypeScript do not. Use `elevated` for them.

Web requests are a separate switch. `capabilities.network.enabled` decides in a project. A run without a `govern.json` needs `--allow-network`.

| Limit | `restricted` | `standard` | `elevated` | `unrestricted` |
|---|:---:|:---:|:---:|:---:|
| CPU time per block | 10 s | 30 s | 60 s | none |
| Largest file a block may write | 10 MB | 100 MB | 1000 MB | none |

Memory per block is 512 MB unless `runtime.memory_limit` says otherwise. On a Mac that holds for JavaScript only: a program that a run starts has no memory limit there, and NAAb says so when it starts. `limits.timeout.global` or `--timeout` bounds the whole run.

---

## 3. Files, Network, Environment

```json
{
  "version": "5.0",
  "mode": "enforce",
  "capabilities": {
    "filesystem": {
      "mode": "write",
      "allowed_paths": ["./data", "./out"],
      "blocked_paths": ["./data/customers"]
    },
    "network": { "enabled": true, "allowed_hosts": ["api.example.com"], "allowed_ports": [443] },
    "env_vars": { "blocked_read": ["AWS_SECRET_ACCESS_KEY"] },
    "shell": { "enabled": false }
  }
}
```

- `filesystem.mode` is `none`, `read` or `write`.
- A path or a variable in a list is a name, not a pattern. `"secrets/"` covers everything in that folder. A file ending such as `*.key` cannot be blocked today: name each file, or put them in one folder. Nothing is filled in either, so write out your home folder. A list that holds a `*`, a `?`, a `~/`, a `$HOME/` or a name with a space at its end stops NAAb at the start, and the message says what to write.
- When an allowed and a blocked path both match, the longer one decides. When they are equally long, the block wins.
- Links and `..` are resolved before a path is compared.
- `govern.json`, its signature, the files it inherits from, the trusted keys and the run's own records can never be written by the program.
- Requests to private, loopback and link-local addresses are always refused, whatever name was used to reach them.
- A blocked variable is withheld from polyglot blocks and from the programs they start.

On Linux with Landlock, the kernel applies the file rules, and the network switch and ports for TCP, to every program NAAb starts and to Python blocks. `"security": {"os_confinement": "required"}` refuses to run where that is not possible.

---

## 4. Checks

Checks read code before it runs. [Chapter 21](book/chapter21.md#214-checks-on-code) lists them.

```json
{
  "languages": {
    "per_language": {
      "python": {
        "banned_functions": ["eval(", "exec("],
        "imports": { "blocked": ["os", "subprocess", "ctypes"] }
      }
    }
  },
  "restrictions": {
    "dangerous_calls": { "level": "hard" },
    "shell_injection": { "level": "hard" }
  },
  "code_quality": { "no_secrets": "hard" }
}
```

They compare text. A program can put a name together while it runs and pass them. Capabilities and the sandbox are what hold an unwilling program.

| `mode` | What it does |
|---|---|
| `enforce` | Refuses what the checks are set to refuse |
| `audit` | Records it, and runs everything |
| `off` | Nothing |

| `level` | What it does |
|---|---|
| `hard` | Ends the run, exit code 3 |
| `soft` | Ends the run, exit code 3, unless `--governance-override` was given |
| `detect` | Refuses the step; the program can catch it |
| `advisory` | Warns |

---

## 5. Command Line

| Option | What it does |
|---|---|
| `--sandbox-level LEVEL` | `restricted`, `standard`, `elevated` or `unrestricted` |
| `--timeout SECONDS`, `--memory-limit MB` | Tighter limits for this run |
| `--no-governance` | Run where there is no `govern.json`. One that exists still applies in full. |
| `--governance-override` | Lift soft rules for this run. `integrity.blocked_flags` can forbid it. |
| `--env NAME` | Apply one of the file's `environments`. It can only make the rules stricter. |
| `--agent-id NAME` | Run as one of the file's `agents`, with that agent's limits |
| `--governance-report FILE`, `--governance-sarif FILE`, `--governance-junit FILE` | Write a report |
| `--governance-dashboard` | Print a summary to standard error |

| Exit code | Meaning |
|---|---|
| 0 | Finished |
| 1 | An error, or something the sandbox refused |
| 2 | A `quality_gate` condition was met |
| 3 | A governance rule refused it |
| 4 | `govern.json` does not load, or asks for something this machine cannot do |

---

## 6. Signing

```bash
naab-lang --keygen signing-key.pem
naab-lang --trust-key signing-key.pem.pub
NAAB_SIGNING_KEY=signing-key.pem naab-lang --sign-governance
```

With a trusted key on the machine, an unsigned or changed `govern.json` stops the run. Without one, NAAb warns. For a shared machine, put the public key in `/etc/naab/trusted-keys`, owned by root and writable by root alone. That directory is then the only one that counts, for every user.

The same key signs a koban (a one-file app). On a machine with a trusted key an app refuses to start without a trusted signature, and `naab-lang inspect` checks the file without running it: [One-file apps](one-file-apps.md#signing-an-app).

---

## 7. Records

```json
{
  "telemetry": {
    "enabled": true,
    "output_file": "telemetry.jsonl",
    "tamper_evidence": { "enabled": true, "hmac_key_env": "TELEMETRY_KEY" }
  }
}
```

Each line carries the hash of the one before. With a key, only someone who has it can rebuild the chain. The program cannot read the variable that holds it.

```bash
naab-lang --verify-telemetry-chain telemetry.jsonl   # 0 intact, 1 broken, 2 nothing to verify
naab-gov replay telemetry.jsonl                      # do the recorded decisions follow from the evidence?
```

---

## 8. Common Cases

### Code you do not trust

```bash
naab-lang --no-governance --sandbox-level restricted script.naab
```

No files, no network, no blocks in other languages. For more than that, write a `govern.json` with the shell off, and run on Linux with Landlock.

### Continuous integration

```bash
naab-gov lint app.naab --sarif results.sarif              # checks only, runs nothing
naab-lang app.naab --env ci --governance-junit report.xml
```

### Accepting today's findings, refusing new ones

```json
{
  "governance_baseline": {
    "enabled": true,
    "path": ".naab/governance-baseline.json",
    "fail_on_regression": true
  }
}
```

Save the present state once with `naab-lang --governance-baseline-save app.naab`. Later runs fail when they do worse.
