# Security Model

What NAAb protects against, what it does not, and where each layer applies. To report a vulnerability, see [SECURITY.md](../SECURITY.md).

## Who it is for

The usual author of a NAAb program is an AI model, and the usual reader is the person who wrote `govern.json`. NAAb assumes the program may be wrong, careless, or steered by something it read. It does not assume the operator is hostile: whoever can edit `govern.json`, hold its signing key or control the machine decides the rules.

## Layers

| Layer | When | What it holds |
|---|---|---|
| **Code checks** | Before a block or function runs | Made-up APIs, stubs, injection, hardcoded secrets, banned functions and imports, contracts |
| **Capability gates** | At each file, network, shell, environment and agent call | The project's policy, narrowed by an agent's role, a function's scope, a signed manifest or a lease |
| **Sandbox** | At the same calls | The level in `security.sandbox_level`: `restricted`, `standard` (the default under `enforce`), `elevated`, `unrestricted` |
| **OS confinement** | Every process a program starts, and embedded Python | Landlock, on Linux under `enforce`: the file rules, and TCP from ABI 4 |
| **Tracking** | Over the whole run | Taint from source to sink, dangerous sequences, agent drift |
| **Evidence** | During and after the run | A hash-chained record of decisions, an audit trail, signed refusals |

## Levels

| Level | What a broken rule does |
|---|---|
| **HARD** | Blocks. No flag and no `try`/`catch` gets past it; exit code 3 |
| **SOFT** | Blocks, unless the run passes `--governance-override`; exit code 3 |
| **ADVISORY** | Warns and continues |
| **DETECT** | Blocks, but `try`/`catch` can catch it; meant for test configurations |

## The program and its own rules

`govern.json`, its signature, the files it inherits from and the trusted keys are protected: the program can neither read nor change them. A change to `govern.json` during a run is accepted only if it tightens the rules. Signed with Ed25519, any edit by someone without the key stops the next run.

## What it does not protect against

- **Code that hides what it does.** The code checks read text, and a determined author can build text at run time. The capability gates, the sandbox and OS confinement do not depend on reading it.
- **Separate processes outside Linux.** Shell, Node, Ruby, PHP and the compiled languages run as separate processes. Where Landlock is missing (macOS, Windows, an older kernel, audit mode) path and host rules do not reach them. `capabilities.shell.enabled: false` refuses them on every platform.
- **Flows taint tracking cannot see.** It follows values through NAAb code, and marks what a block returns as untrusted. It does not look inside a block.
- **The machine itself.** Memory errors in an executor, a hostile kernel, another user with root.

Details and measurements: [GOVERNANCE-LIMITS.md](GOVERNANCE-LIMITS.md) and the [protection map](protection-map.md). Settings and examples: the [security guide](SECURITY_GUIDE.md).
