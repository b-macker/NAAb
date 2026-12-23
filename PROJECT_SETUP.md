# Setting Up a Project for AI Coding Agents

This guide sets up a project where an AI assistant writes and runs NAAb code, and `govern.json` decides what that code may do. You need `naab-lang` and `naab-gov` on your `PATH` ([INSTALL.md](INSTALL.md)).

## 1. Create the Project

```bash
mkdir my-project && cd my-project
naab-lang init
```

`init` writes three files: `naab.toml` (the project's name and packages), `govern.json` (what programs may do) and `.gitignore`. The standard `govern.json` lets a program read files in the project, refuses writes and network access, and checks code for secrets, stubs, swallowed errors and similar.

`naab-lang init --governance-preset strict` starts stricter. `--languages python,javascript` picks the languages.

## 2. Adjust `govern.json`

Change what the project needs, and leave the rest. Common changes:

```json
{
  "languages": { "allowed": ["python", "javascript", "sql"] },
  "capabilities": {
    "filesystem": { "mode": "write", "allowed_paths": ["./data", "./src"] },
    "network": { "enabled": true, "allowed_hosts": ["api.example.com"] },
    "shell": { "enabled": false }
  }
}
```

Turn the shell off unless the project needs it. It is the widest permission there is.

Say what your main functions must do. A stub cannot pass a contract:

```json
{
  "contracts": {
    "functions": {
      "classify": {
        "return_one_of": ["critical", "warning", "normal"],
        "must_vary": [{ "key": "", "across": "level", "fixtures": [1, 50, 99] }]
      },
      "mean": {
        "requires": "len(values) > 0",
        "must_produce": [{ "args": [[1, 2, 6]], "expect": 3.0 }]
      }
    }
  }
}
```

Give a rule a `rationale`, and a refusal shows it to the assistant:

```json
{
  "code_quality": {
    "no_pii": { "level": "hard", "rationale": "Customer data must not appear in logs or tests." }
  }
}
```

[Chapter 21](docs/book/chapter21.md) is the reference. `naab-gov diff OLD NEW` lists what an edit allows or refuses.

## 3. Sign It

An assistant that can edit files can also edit `govern.json`. A signature stops that from working unnoticed. Create a key once:

```bash
naab-lang --keygen ~/.naab/keys/signing.pem
naab-lang --trust-key ~/.naab/keys/signing.pem.pub
```

Sign after every edit:

```bash
export NAAB_SIGNING_KEY=~/.naab/keys/signing.pem
naab-lang --sign-governance
```

Commit `govern.json` and `govern.json.sig` together. Keep the private key where the assistant cannot read it: anyone with it can sign.

Once a key is trusted on a machine, a `govern.json` that is unsigned, or was changed after signing, stops every run there (exit code 3). Without a trusted key, NAAb can only warn that it cannot verify the file. On Linux and macOS, a key in `/etc/naab/trusted-keys`, owned by root, counts for every user and cannot be avoided by changing the environment.

| Message | Cause | What to do |
|---|---|---|
| `signature does not match` | The file was edited after signing | Look at the change, then sign again |
| `signed but no trusted keys are installed` | This machine has no key | `naab-lang --trust-key KEY.pub` |

`naab-lang --list-keys` shows the trusted keys.

## 4. Tell the Assistant About NAAb

Copy [`CLAUDE-TEMPLATE.md`](CLAUDE-TEMPLATE.md) into the project as `CLAUDE.md` or `AGENTS.md`, and fill in its last section. It holds the syntax an assistant usually gets wrong.

NAAb shows sections of `CLAUDE.md`, `AGENTS.md` and `README.md` that fit when it refuses something, so a heading named after a rule, such as "No PII", reaches the assistant at the right moment. With `"project_context": {"enabled": true}`, NAAb also turns some of the sentences in these files into rules. [Writing rules NAAb reads](docs/writing-rules-naab-reads.md) shows which.

An assistant that speaks MCP can run NAAb itself: see [MCP server](README.md#mcp-server).

## 5. Work

Ask the assistant to run this after each change:

```bash
naab-gov lint src/main.naab     # check, run nothing
naab-lang src/main.naab         # run
```

A refusal names the rule and the line and shows a repaired example. If the assistant tries to change `govern.json` instead of the code, the signature check stops the next run.

To check a patch before you merge it, compare the two trees:

```bash
naab-gov patch-check ../main-checkout .
```

It refuses a patch that touches a governance file, edits an existing test, or breaks a contract.

## 6. Agents Inside the Program

A program can also call models. Each one is an entry in `agents`:

```json
{
  "agents": {
    "researcher": {
      "provider": "gemini",
      "model": "gemini-2.5-flash",
      "api_key_env": "GEMINI_API_KEY",
      "system_prompt": "You answer from the search results only.",
      "max_turns": 20,
      "tools_enabled": true,
      "tools": ["search_notes"],
      "allowed_actions": ["AGENT_SEND", "TOOL_EXEC"],
      "output_contract": { "format": "json", "required_fields": ["answer", "source"] }
    }
  },
  "agent_dispatch": { "hard_stop": { "max_calls_per_run": 100 } }
}
```

<!-- example: needs a model and its key -->
```naab
use agent

fn search_notes(query) {
    let hits = []
    for line in file.read_lines("data/notes.txt") {
        if line.contains(query) { hits.push(line) }
    }
    return {"results": hits}
}

main {
    agent.register_tool("search_notes", search_notes, {
        "description": "Search the project's notes",
        "parameters": {"query": {"type": "string"}}
    })
    let researcher = agent.create("researcher")
    let reply = agent.send(researcher, "What did we decide about caching?")
    print(json.parse(reply["content"])["answer"])
}
```

A tool runs only when `govern.json` lists it and the program registers it. [Chapter 20](docs/book/chapter20.md) covers agents.

## 7. Look at What Happened

`init` switches the run record on. After a session:

```bash
naab-gov history telemetry.jsonl                    # refusals, and what became of them
naab-gov replay telemetry.jsonl                     # is the record complete and unchanged?
```

To send the record to another system as it is written:

```json
{
  "telemetry": {
    "enabled": true,
    "output_file": "telemetry.jsonl",
    "webhook_url": "https://logs.example.com/naab",
    "webhook_auth_env": "LOGS_TOKEN"
  }
}
```

## 8. Sharing a Policy

Several projects can build on one file:

<!-- example: needs the shared file -->
```json
{
  "extends": "./policies/base.json"
}
```

A project adds to the shared rules and cannot loosen them. The shared file needs its own signature.
