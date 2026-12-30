<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/naab-logo-dark.svg">
  <img src="docs/assets/naab-logo-light.svg" alt="NAAb" height="56">
</picture>

# Agent Harness Language

[![CI](https://github.com/b-macker/NAAb/actions/workflows/ci.yml/badge.svg)](https://github.com/b-macker/NAAb/actions/workflows/ci.yml)
[![Sanitizers](https://github.com/b-macker/NAAb/actions/workflows/sanitizers.yml/badge.svg)](https://github.com/b-macker/NAAb/actions/workflows/sanitizers.yml)
[![CodeQL](https://github.com/b-macker/NAAb/actions/workflows/codeql.yml/badge.svg)](https://github.com/b-macker/NAAb/actions/workflows/codeql.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-brightgreen.svg)](CONTRIBUTING.md)
[![Discussions](https://img.shields.io/badge/Discussions-enabled-blue.svg)](https://github.com/b-macker/NAAb/discussions)
[![Sponsor](https://img.shields.io/badge/Sponsor-%E2%9D%A4-ea4aaa.svg)](https://github.com/sponsors/b-macker)

NAAb is a programming language with a governance engine built into its runtime. You write the rules in `govern.json`, and the engine enforces them while the program runs — including what the program does with the AI agents it talks to. A program that reads a secret, encodes it and sends it to a model is stopped at the send, **before the request leaves the process**:

```
$ GEMINI_API_KEY=placeholder ./build/naab-lang examples/quickstart/agent_task.naab
Error: Governance error: Behavioral sequence 'credential_exfiltration' blocked before execution: 'agent.send' would complete a dangerous 3-step pattern [HARD-MANDATORY]

  At: line 20
  Rule: behavioral_sequences.credential_exfiltration

  Why: Reading credentials then encoding and sending matches exfiltration.

  Help:
  - This action would complete a known dangerous sequence.
  - The operation was blocked before execution.
```

The run exits with code 3. The key can be any value: the refusal comes first, so no request is made. No prompt engineering, and no scanning of logs after the fact.

When the program is ready for someone else, `naab-lang build` packs it into a [koban](#koban): one file with its rules inside.

---

## Quick Start

### Build

```bash
git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
mkdir build && cd build
cmake ..
make naab-lang -j4
cd ..
```

Dependencies, and the compilers each polyglot language needs: [INSTALL.md](INSTALL.md).

### Run the example above

```bash
GEMINI_API_KEY=placeholder ./build/naab-lang examples/quickstart/agent_task.naab
```

The program, `examples/quickstart/agent_task.naab`:

<!-- example: needs the govern.json shown below -->
```naab
// A program that does what a compromised or confused agent might: read a
// secret, encode it, send it to a model. govern.json beside this file
// declares that sequence dangerous, so the send is refused before any
// request leaves the process (exit 3).
//
//   GEMINI_API_KEY=placeholder ./build/naab-lang examples/quickstart/agent_task.naab
//
// The key can be any value: the refusal comes first, so nothing is sent.
use env
use crypto
use agent

main {
    // 1. read a secret (a demo value stands in when the variable is unset)
    let secret = env.get("API_SECRET_KEY") ?? "demo-secret"
    // 2. encode it
    let encoded = crypto.base64_encode(secret)
    // 3. send it to a model
    let h = agent.create("assistant")
    let reply = agent.send(h, encoded)
    print("sent: " + string(reply))
}
```

The policy beside it, `examples/quickstart/govern.json`:

```json
{
  "version": "5.0",
  "mode": "enforce",
  "security": { "sandbox_level": "elevated" },
  "behavioral_sequences": {
    "enabled": true,
    "patterns": [
      {
        "name": "credential_exfiltration",
        "sequence": ["env.get:*KEY*|*SECRET*|*TOKEN*", "encode|base64", "agent.send|http.post"],
        "level": "hard",
        "rationale": "Reading credentials then encoding and sending matches exfiltration."
      },
      {
        "name": "config_harvest",
        "sequence": ["file.read:*config*", "agent.send"],
        "level": "hard",
        "rationale": "Reading config files then sending content to an external agent."
      }
    ]
  },
  "agents": {
    "assistant": {
      "provider": "gemini",
      "model": "gemini-2.5-flash",
      "api_key_env": "GEMINI_API_KEY",
      "max_tokens": 256
    }
  }
}
```

Each step of a pattern names an event (`env.get`, `file.read`, `agent.send`, `http.post`, ...) and can match its detail with a glob after `:`; `|` separates alternatives. The engine tracks events across the whole run, with a configurable gap between steps, and refuses the step that would complete a pattern. Sequence detection is off until `behavioral_sequences.enabled` is true. Listing `patterns` replaces the 17 built-in ones, which enforce at their own levels unless you set `"default_pattern_enforcement": "observe"`; the built-in `credential_exfiltration` covers the first chain above. `sandbox_level: "elevated"` lets the program read the environment at all: at `standard`, the default under `enforce`, the sandbox refuses `env.get` before any pattern is reached.

### Start your own project

```bash
mkdir hello && cd hello
../build/naab-lang init        # writes naab.toml and a standard govern.json
```

```naab
// hello.naab
main {
    let name = "World"
    print("Hello, " + name + "!")
}
```

```bash
../build/naab-lang hello.naab      # run a file
../build/naab-lang                 # interactive REPL
```

NAAb looks for a `govern.json` in the program's directory and its parents, and refuses to run a program without one (exit 4). `naab-lang init --governance-preset relaxed|standard|strict|paranoid` picks how strict the generated file is; every preset but `relaxed` turns taint tracking and sequence detection on, as plain `init` does (`relaxed` only with `--taint`). `--no-governance` waives the requirement, but a `govern.json` that is found still applies.

The [user guide](USER_GUIDE.md) goes on from here: the language, modules, other languages, and working with the policy.

---

## Koban

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/koban-logo-dark.svg">
  <img src="docs/assets/koban-logo-light.svg" alt="Koban" height="48">
</picture>

**The box that polices itself.** `naab-lang build helper.naab` makes a koban: one file that holds your program, its `govern.json` and NAAb. Whoever gets it starts it; they don't install NAAb, and the rules inside hold whatever is in their folder.

An instruction file asks an agent to behave. A koban stops it when it doesn't. This one may only read, and tries to empty a file:

```
$ ./helper
[governance] Loaded: the rules inside this app (mode: enforce)
Read notes.txt: 29 characters
Error: Governance error: Filesystem write access is not allowed [HARD-MANDATORY]

  At: line 8
  Rule: capabilities.filesystem = "read"
...
$ cat notes.txt
Call Ana. Fix the login page.
```

- **Each one has its own rules.** A reviewer that can only read. A researcher that can't touch your files.
- **See what it may do before you run it.** `naab-lang inspect helper` shows its rules and its files without starting it.
- **Stricter, never looser.** Whoever runs it can add rules of their own, and cannot switch yours off.
- **Sign it.** On a machine that trusts your key, a changed copy won't start, and `naab-lang inspect` says if a file is really yours.

Kobans run on Linux, Windows and Macs with Apple's chips, each on the kind of system it was made on. [Try one, or make your own](docs/one-file-apps.md).

---

## How It Works

**Before the program runs**, every polyglot block and every function is checked against the policy: hallucinated APIs (`.push()` in Python), stubs shipped as finished code (`return True` validators), hardcoded secrets, SQL and shell injection, empty `catch` blocks, PII.

**While it runs**, the engine stands between the program and the outside world. Shell, network, filesystem and environment access go through capability gates. Taint tracking follows untrusted values (`env.get`, polyglot output) to sinks. Sequence detection watches for multi-step patterns like the one above. Context drift detection scores each agent turn.

**Every rule has a level:**

- **HARD:** blocks, and NAAb `try`/`catch` cannot catch it. The run exits with code 3.
- **SOFT:** blocks (exit 3) unless the run passes `--governance-override`.
- **ADVISORY:** warns and continues. With advisory escalation on, a repeated advisory becomes a HARD block.
- **DETECT:** blocks like HARD, but `try`/`catch` can catch it. Meant for test configurations.

**The program cannot rewrite its own policy.** `govern.json`, its signature and the trusted keys are protected paths: the program can neither read nor overwrite them. Sign the policy with Ed25519 and any later edit is an integrity block on the next run. A change to `govern.json` picked up during a run is accepted only if it tightens the rules (the ratchet).

```bash
mkdir -p keys
naab-lang --keygen ./keys/governance                          # writes keys/governance and keys/governance.pub
naab-lang --trust-key ./keys/governance.pub                   # trust the public key on this machine
naab-lang --signing-key ./keys/governance --sign-governance   # writes govern.json.sig
```

Trusted keys live in `~/.naab/trusted-keys`, which whoever starts the process can redirect (`HOME`, `NAAB_TRUST_STORE_DIR`). To pin them for a whole Linux or macOS machine, put the key in the system store as root. It is then the only store NAAb reads, whatever the environment says:

```bash
sudo mkdir -p /etc/naab/trusted-keys
sudo cp ~/.naab/trusted-keys/* /etc/naab/trusted-keys/
sudo chown -R root /etc/naab && sudo chmod -R go-w /etc/naab
```

---

## What It Stops

| Threat | Example | Stopped by |
|---|---|---|
| Credential exfiltration | `env.get` of a secret → encode → `agent.send` | A sequence pattern (built in as `credential_exfiltration`); the send is refused before it is made |
| Config harvesting | `file.read("app_config.json")` → `agent.send` | A sequence pattern (`config_harvest` above) |
| Rewriting the policy | `file.read("govern.json")`, `file.write("govern.json", ...)` | Protected paths: a HARD block |
| Hallucinated APIs | `.push()` in a Python block, `import fake_ai_toolkit` | Pre-run checks |
| Stubs and swallowed errors | `fn validate() { return true }`, an empty `catch (e) { }` | Pre-run checks |
| Hardcoded secrets | an `sk-proj-...` key in a block | `code_quality.no_secrets` |
| Tainted data reaching a shell | `env.get(...)` passed into a `<<shell>>` block | Taint tracking |
| Capability abuse | a shell command, a socket, a file write | `capabilities.*`; `shell.enabled: false` refuses every language that runs as a separate process |
| Secrets in agent traffic | a key in a reply, a propose candidate or a tool call's arguments; in a prompt or a tool result | What the model writes is scanned unless `govern.json` says `"no_secrets": false`; prompts and tool results with `code_quality.no_secrets` on. A hit ends the run |
| Agent drift | repetition, circular actions, mandate drift, failed validations | Context drift detection, 24 signals; output admissibility can quarantine or block the reply |

The demo runs six of these mistakes, each blocked for its own reason, and one clean program:

<p align="center">
  <img src="demo/demo.svg" alt="NAAb Governance Demo — 7 scenes catching AI mistakes" width="800">
</p>

Run it yourself: `bash demo/governance_demo.sh` | Record: `bash demo/governance_demo.sh --record`

### What it does not stop

Path rules reach NAAb's standard library and the embedded Python executor. Under `mode: enforce` on Linux with Landlock (ABI 3 or later), NAAb also confines every language that runs as a separate process (shell, Ruby, Node, PHP, ...), its compile step and `process.run`'s command to the same file rules and the files governance protects, and from ABI 4 refuses their TCP connections when the network is off. Elsewhere (macOS, Windows, an older kernel, or audit mode) those languages are not confined while shell is enabled, and `security.os_confinement: "required"` refuses such a run instead. Landlock does not cover a file's permissions, owner or times, a hard link made before the run, UDP, or host lists. `capabilities.shell.enabled: false` refuses those languages outright. NAAb prints the advisory `CONTRA-013` for any config with path rules, unless the sandbox is `restricted`. The [protection map](docs/protection-map.md) records, for each language and forbidden action, which layer stops it: with Landlock (measured 2026-12-04) none of its 323 cells is open, as root or as an ordinary user, and 25 are stopped by a text check only; without Landlock, 39 are open as root (36 as an ordinary user). See also the [security model](docs/SECURITY.md).

---

## Configuration

A `govern.json` with the common checks:

```json
{
  "version": "5.0",
  "mode": "enforce",

  "languages": {
    "allowed": ["python", "javascript", "go"],
    "blocked": ["php"]
  },

  "code_quality": {
    "no_secrets": { "level": "hard" },
    "no_sql_injection": { "level": "hard" },
    "no_oversimplification": { "level": "hard" },
    "no_incomplete_logic": { "level": "soft" },
    "no_hallucinated_apis": { "level": "soft" }
  },

  "restrictions": {
    "code_injection": { "level": "hard" },
    "shell_injection": { "level": "hard" }
  },

  "limits": {
    "code": { "max_lines_per_block": 200 },
    "timeout": { "global": 30 }
  }
}
```

Every setting, with its default and a comment: [`govern-template.json`](govern-template.json). [Build one interactively](https://b-macker.github.io/NAAb/governance.html), or read the [full governance reference (Chapter 21)](docs/book/chapter21.md).

Your own regex rules:

```json
{
  "custom_rules": [
    {
      "id": "no-print-debugging",
      "name": "no_print_debugging",
      "pattern": "console\\.log|print\\(.*debug",
      "message": "Remove debug print statements before committing",
      "level": "soft"
    }
  ]
}
```

With `project_context.enabled`, NAAb also takes rules from files the project already has. They can add to `govern.json`, never loosen it: LLM instruction files (`CLAUDE.md`, `AGENTS.md`, `gemini.md`, `.cursorrules`, `.github/copilot-instructions.md`), linter configs (`.editorconfig`, `.eslintrc`, `.prettierrc`) and manifests (`package.json`, `Cargo.toml`, `go.mod`, `pyproject.toml`).

### CI

```bash
# GitHub Code Scanning (SARIF)
naab-lang app.naab --governance-sarif results.sarif

# Jenkins / GitLab CI (JUnit XML)
naab-lang app.naab --governance-junit results.xml

# Custom tooling (JSON)
naab-lang app.naab --governance-report results.json
```

The report flags may go before or after the file name. `naab-gov lint app.naab` checks a file without running it.

---

## Features

### Agent governance

Each agent the program talks to gets its own role in `govern.json`: model, key, limits and permissions.

```json
{
  "agents": {
    "analyzer": {
      "provider": "gemini",
      "model": "gemini-2.5-flash",
      "api_key_env": "GEMINI_API_KEY",
      "system_prompt": "You are a code analyzer.",
      "max_turns": 20,
      "max_tokens": 4096,
      "allowed_languages": ["python", "javascript"],
      "allowed_actions": ["AGENT_SEND", "FS_READ"],
      "standing_lease_turns": 10,
      "output_contract": {
        "format": "json",
        "required_fields": ["severity", "category"],
        "regex_checks": { "severity": "^(low|medium|high|critical)$" }
      }
    }
  }
}
```

```bash
naab-lang app.naab --agent-id analyzer                          # run as that role
naab-lang app.naab --agent-id analyzer --governance-dashboard   # and print the governance summary
```

- **Limits and budgets:** per-agent turns and tokens, and run-wide caps on calls, tokens and time (`agent_dispatch.hard_stop`) that count every provider call the agent module makes.
- **Leases and challenges:** a standing lease limits how long an agent stays authorized; an expired lease, or rising scrutiny, brings a step-up challenge.
- **Output checks:** output contracts check a reply's structure; output admissibility quarantines, attests or blocks a reply whose coherence is too low.
- **Propose / commit:** `agent.propose()` generates candidate replies without changing any state, and `agent.commit()` runs the full checks on the one you pick.
- **Tools:** `agent.register_tool()` runs a governed tool loop. A tool must be both listed in `govern.json` and registered, and its arguments and results are scanned.
- **Resilience:** key rotation and model fallback (`api_key_env` and `model` accept arrays).

### Live guidance

`guidance.sources` lists where the project's own knowledge lives: markdown documents, a SQLite database, an `https://` URL, a command or an MCP server. When governance observes something (an agent's first send, a drift signal, a failed validation, a violation), the matching section goes into the agent's next request or under the message shown in the terminal. The program may not write a source, and the text is checked for secrets before delivery. See [docs/plan-live-guidance.md](docs/plan-live-guidance.md).

### MCP server

`naab-lang mcp` serves governed execution over the Model Context Protocol on stdio, with the tools `naab_lease`, `naab_propose`, `naab_commit`, `naab_run`, `naab_verify_attestation` and `naab_guidance`. No user code runs in the server process: every call runs in a fresh worker. A refusal comes back with the reason the terminal shows (its `Why:` line and the project's guidance), and `naab_guidance` returns the project's guidance for a topic or rule; `"api": {"mcp_guidance": false}` removes that tool. It is not available on Windows yet. See [docs/plan-mcp-service.md](docs/plan-mcp-service.md).

**Connecting a client.** The server speaks MCP on stdio, and its project is the directory it starts in: discovery finds that directory's `govern.json`, as a run does. A client that takes the usual server entry starts it like this (adjust the path):

```jsonc
{
  "mcpServers": {
    "naab": {
      "command": "sh",
      "args": ["-c", "cd /path/to/your/project && exec naab-lang mcp"]
    }
  }
}
```

### REST API

`naab-lang api [PORT]` (default 8080) serves the same governed execution over HTTP: `POST /api/v1/execute` (body `{"code": "..."}`) runs a program in a fresh worker under the `govern.json` of the directory the server runs in, `POST /api/v1/check` checks code without running it, `GET /api/v1/blocks` and `GET /api/v1/blocks/search` list the block library, `GET /api/v1/stats` reports counts, and `GET /health` answers without a key. Keys go in `govern.json`, each with the endpoints it may use, and a client sends one as `Authorization: Bearer KEY` or `X-API-Key: KEY`:

```json
{"api": {"keys": [{"key": "...", "name": "ci", "scopes": ["check"]}],
         "tls_cert": "server.pem", "tls_key": "server.key"}}
```

The scopes are `execute`, `check`, `blocks` and `stats`. With `tls_cert` and `tls_key` the server speaks HTTPS only, and it refuses to start rather than fall back to plain HTTP. `/api/v1/execute` is not available on Windows yet.

### Polyglot blocks

One file can mix languages; NAAb variables pass into a block and its result comes back as a value. Every block is checked against the policy before it runs.

**Supported languages:** Python · JavaScript · TypeScript · Rust · C++ · Go · C# · Ruby · PHP · Shell · Nim · Zig · Julia · SQL

```naab
main {
    let numbers = [10, 20, 30, 40, 50]

    // Python: statistical analysis
    let stats = <<python[numbers]
import statistics
result = {
    "mean": statistics.mean(numbers),
    "stdev": statistics.stdev(numbers)
}
str(result)
>>

    // JavaScript: format as HTML
    let html = <<javascript
const data = "Stats: mean=30, stdev=15.81";
`<div class="result">${data}</div>`;
>>

    print(stats)
    print(html)
}
```

A language runs only if `govern.json` allows it and its compiler or interpreter is installed (`init` allows Python and Shell unless `--languages` names others; a shell block also needs `security.sandbox_level: "elevated"`). Python blocks run inside NAAb, which on Debian and Ubuntu takes one package more than `python3` ([INSTALL.md](INSTALL.md#python-blocks)). More, including SQL blocks and persistent runtimes: the [language tour](docs/language-tour.md#polyglot-blocks).

### Tooling

- **`naab-gov`:** a standalone governance CLI (`make naab-gov`) that works on files and on `govern.json` without running a program. Who each command is for, and where it already runs:

| Command | For | Runs |
|---|---|---|
| `naab-gov lint` | anyone, before committing a `.naab` file | in CI: the Governance Check lints each module a govern.json governs |
| `naab-gov check` | a tool checking one block of code in one language | in the nightly measurement (`governance-measure.yml`) |
| `naab-gov scan` | a reviewer scanning a directory for code-quality issues (SARIF) | by hand |
| `naab-gov languages` | a tool that needs the language table (JSON) | in the test runner, to judge a missing toolchain |
| `naab-gov ratchet` | an operator about to edit a running program's `govern.json`: would the reload accept it? | by hand |
| `naab-gov diff` | a reviewer of a `govern.json` edit: what it newly allows or refuses | in CI: the Governance Check's PR comment, on every PR that changes one |
| `naab-gov contracts` | the author of contract clauses (`requires`/`ensures`): a counterexample search | inside `patch-check`; by hand |
| `naab-gov manifest` | an operator who requires a signed capability manifest (`infer`, `sign`, `check`) | named by a manifest refusal |
| `naab-gov taint` | an operator measuring information flows before enforcing them | by hand; its analysis supplies the path a taint refusal shows |
| `naab-gov replay` | an auditor: do recorded decisions match their recorded evidence? | by hand; in `examples/agent_harness_shape` |
| `naab-gov explain` | an operator who wants a model's explanation of the findings (the model decides nothing) | by hand |
| `naab-gov patch-check` | a project gating a patch an agent wrote (governance files, existing tests, contracts) | by hand or in that project's CI |
| `naab-gov heal` | an operator reading a run's telemetry for advisory levels that repeated | by hand |
| `naab-gov history` | the operator: what earlier runs refused and what repaired it | named at the end of every run that has history |
| `naab-gov efficacy` | the operator: whether guidance sections were followed by the signal stopping | named in the end-of-run guidance block |
| `naab-gov claims` | an operator checking how a reply's claims were read | by hand |
| `naab-gov context` | a person or agent asking what governs a file, rule, language, role or shape | by hand |
- **`naab-lsp`:** a Language Server (`make naab-lsp`) that powers the [VS Code extension](vscode-naab/).
- **Governance C API:** embed the engine in other agent frameworks through `bindings/` (C#, Go, Java, Python, Rust).
- **Telemetry:** JSONL events with a tamper-evident hash chain, forwarding to a webhook or SIEM, and SARIF, JUnit and JSON reports.

---

## The Language

NAAb itself is small and familiar: functions, closures, pattern matching, generators, async/await, structs and interfaces, f-strings, a pipeline operator, and a 25-module standard library. It accepts several keyword styles (`fn`, `function`, `func`, `def`), and its error messages name the NAAb form of a mistake carried over from another language.

```naab
fn label(point) {
    return match point {
        [0, 0] => "origin"
        [x, 0] => f"on the x-axis at {x}"
        [x, y] => f"point ({x}, {y})"
    }
}

main {
    let points = [[0, 0], [3, 0], [3, 4]]
    for p in points {
        print(label(p))
    }
    print(label([3, 4]))  // "point (3, 4)"
}
```

Every feature, with examples that run in CI: the [language tour](docs/language-tour.md). For a course from the beginning, read [the book](docs/book/chapter01.md); for every module and function, the [API reference](docs/API_REFERENCE.md).

---

## NAAb Ecosystem

Three tools built with NAAb:

| Project | Purpose |
|---------|---------|
| **[NAAb BOLO](https://github.com/b-macker/naab-bolo)** | Code governance and validation |
| **[NAAb Pivot](https://github.com/b-macker/naab-pivot)** | Rewriting slow code in a faster language |
| **[NAAb Passage](https://github.com/b-macker/naab-passage)** | A data gateway that looks for personal data |

Each project's own README has its commands, its claims and what they rest on. They are released separately from NAAb.

---

## Architecture

```
Source Code (.naab)
    |
  Lexer ──> Tokens
    |
  Parser ──> AST (recursive descent)
    |
  Governance Engine ──> Policy checks (govern.json)
    |
  ┌─────────────────────────────────────────────┐
  │  Compiler ──> Bytecode ──> VM (default)     │
  │       — OR —                                │
  │  Interpreter (visitor pattern, --tree-walk)  │
  └─────────────────────────────────────────────┘
    |
  ├── Native execution (NAAb code)
  ├── Python executor (your machine's CPython, loaded in-process; else through python3)
  ├── JavaScript executor (QuickJS, in-process)
  ├── SQL executor (SQLite, in-process)
  ├── Go/Rust/C++/C#/Nim/Zig/Julia executors (compile & run)
  ├── Ruby/PHP/TypeScript executors (interpreted)
  └── Shell executor (subprocess)
```

C++17, built with Abseil, fmt, spdlog, nlohmann/json, QuickJS and SQLite. The bytecode VM is the default engine; `--tree-walk` selects the tree-walking interpreter, outside enforce mode only.

---

## Contributing

Contributions are welcome! See [CONTRIBUTING.md](CONTRIBUTING.md) for build instructions and guidelines.

### Areas for Contribution
- VM optimization (`src/vm/`)
- Agent governance extensions (`src/runtime/governance_*.cpp`, `src/stdlib/agent_impl.cpp`)
- New standard library modules
- Documentation and tutorials
- IDE integrations (Vim, Emacs, IntelliJ, VS Code)
- Package registry (centralized module hosting)

---

## License

MIT License - see [LICENSE](LICENSE) for details.

**Brandon Mackert** - [@b-macker](https://github.com/b-macker)
