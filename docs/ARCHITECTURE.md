# Architecture

How the engine is put together, for people who want to change it. [CLAUDE.md](../CLAUDE.md) is the detailed reference.

## From Text to a Result

```
source → lexer → parser → syntax tree → compiler → bytecode → virtual machine
                                 │                                │
                                 └── checks before the run        └── checks while it runs
                                              both from govern.json
```

| Part | Where | Notes |
|---|---|---|
| Lexer | `src/lexer/` | String interpolation is split in one place, `include/naab/string_interpolation.h` |
| Parser | `src/parser/` | Recursive descent; reports several errors at once |
| Syntax tree | `include/naab/ast.h` | Visitor pattern; every node knows its line |
| Compiler | `src/vm/compiler.cpp` | One pass; applies the checks on function bodies |
| Virtual machine | `src/vm/vm.cpp` | Stack-based; the default engine |
| Tree-walker | `src/interpreter/` | The older engine, `--tree-walk`; not used under an enforced `govern.json` |
| Values | `include/naab/naab_val.h` | 8 bytes each; numbers, booleans and `null` need no allocation |

The two engines must agree. `tests/differential/` runs the same programs on both and compares their output, and [known differences](engine-divergences.md) are written down.

## Governance

| Part | Where |
|---|---|
| Loading `govern.json`, inheritance, reloads | `src/runtime/governance_config.cpp` |
| Decisions, signatures, agents' scores | `src/runtime/governance_engine.cpp` |
| Checks on code | `src/runtime/governance_checks.cpp` |
| Reports and telemetry | `src/runtime/governance_reports.cpp` |
| Sandbox | `src/runtime/sandbox.cpp` |
| Operating-system confinement (Linux Landlock) | `src/runtime/os_confinement.cpp`, `src/runtime/python_confinement.cpp` |
| Signing keys | `src/runtime/trust_store.cpp`, `src/runtime/crypto_utils.cpp` |

A refusal goes through `GovernanceEngine::enforce()`, which records it and applies its level. A check that raises an error of its own instead can be caught by the program, so new checks call `enforce()`.

## Polyglot Blocks

`src/runtime/language_registry.cpp` holds one executor per language, and is the one place that decides whether a language may run.

- **Inside NAAb's process:** Python (the CPython that `python3` names, loaded when NAAb starts by `src/runtime/python_api.c`), JavaScript (QuickJS) and SQL (SQLite, in memory).
- **As separate programs:** Python where NAAb finds no shared library for it (always on Windows), shell, Node, Ruby, PHP, TypeScript, Go, Rust, C++, C#, Nim, Zig and Julia, through `src/runtime/subprocess_helpers.cpp`, which sets their environment, limits and confinement.

`include/naab/polyglot_literal.h` is the one place that writes a NAAb value into another language's source.

## Standard Library

25 modules in `src/stdlib/`, one file each except `io` and `collections`, which are in `stdlib.cpp`. A module that touches files, the network, the environment or processes also needs an entry in the tables that gate it. `CLAUDE.md` lists them.

## Other Programs

| Program | What it is |
|---|---|
| `naab-gov` | Works on `govern.json` without running your code |
| `naab-lsp` | Language server for editors |
| `naab-verify-audit` | Checks an audit trail |
| `naab-lang api`, `naab-lang mcp` | HTTP and MCP servers; each request runs in a process of its own |
| `libnaab`, `naab_governance`, `bindings/` | NAAb and its checks inside C, Python, Go, Rust, Java and C# programs |
