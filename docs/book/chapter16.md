# Chapter 16: Tools

`naab-lang --help` lists every command and option. This chapter covers the ones you will use most.

## 16.1 `naab-lang`

| Command | What it does |
|---|---|
| `naab-lang program.naab` | Run a program |
| `naab-lang init` | Create `naab.toml` and a standard `govern.json` in this directory |
| `naab-lang check program.naab` | Check types without running |
| `naab-lang parse program.naab` | Show how NAAb reads the file |
| `naab-lang fmt program.naab` | Format the file |
| `naab-lang --scan PATH` | Report problems in source files of other languages |
| `naab-lang install USER/REPO` | Install a package from GitHub |
| `naab-lang api PORT` | Serve programs over HTTP |
| `naab-lang mcp` | Serve programs to an AI assistant over MCP |

Options for a run:

| Option | What it does |
|---|---|
| `--timeout SECONDS` | Time limit for the whole run, 30 by default |
| `--memory-limit MB` | Memory limit for each block, 512 by default |
| `--sandbox-level LEVEL` | `restricted`, `standard`, `elevated` or `unrestricted` |
| `--allow-network` | Allow connections in a project that has no `govern.json` |
| `--governance-dashboard` | Print a summary of what governance did |
| `--debug` | Stop at the first statement and step through ([Chapter 12](chapter12.md)) |

A limit in `govern.json` wins over a looser one on the command line.

## 16.2 `naab-gov`

`naab-gov` works on policies and does not run your program, except `naab-gov contracts`, which calls the functions it checks.

| Command | What it does |
|---|---|
| `naab-gov lint program.naab` | Apply the project's checks without running |
| `naab-gov check --language python --file block.py` | Check code in another language |
| `naab-gov diff OLD NEW` | What an edit of `govern.json` newly allows or refuses |
| `naab-gov taint program.naab` | Where untrusted data reaches a dangerous call |
| `naab-gov contracts program.naab` | Look for inputs that break a contract |
| `naab-gov context rule:NAME` | What governs a rule, a language, an agent or a file, and why |
| `naab-gov replay TELEMETRY` | Check a run's record against its own evidence |

## 16.3 Trying Things Out

Running `naab-lang` with no arguments starts a prompt where you type one statement at a time. It loads no `govern.json`, so it does not start in a directory whose policy is enforced or audited.

## 16.4 The Formatter

```bash
naab-lang fmt program.naab              # rewrite the file
naab-lang fmt --check --diff src/*.naab  # show what would change, exit 1 if anything
```

The formatter compares its output with the original before it writes. If the two do not mean the same, it leaves the file alone and says so. Today that is common: it cannot yet print ordinary comments, parentheses you added for clarity, or the text of polyglot blocks. Settings live in `.naabfmt.toml`.

## 16.5 Editors

`naab-lsp` is a language server: completion, hover, go to definition, an outline, and errors as you type, governance findings included. The `vscode-naab` directory holds a Visual Studio Code extension that uses it. Other editors with language-server support can start `naab-lsp` themselves.

## 16.6 Packages

`naab.toml` lists what a project needs. `naab-lang install` fetches it into `naab_modules/`, and `naab.lock` records the exact content of each package, so a changed download is refused:

```bash
naab-lang install user/repo@1.2.0
naab-lang list
naab-lang remove repo
```

A package can bring governance rules of its own. NAAb adds them to `govern.json` and says so. A signed `govern.json` is never edited. The install stops and tells you what to add.

**Next Chapter:** [Chapter 17](chapter17.md) shows complete programs.
