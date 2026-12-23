# Chapter 20: AI Agents

The `agent` module talks to language models. Every agent is described in `govern.json`, so its model, budget and permissions are the project's decision and not the script's.

## 20.1 A First Agent

`govern.json`:

```json
{
  "version": "5.0",
  "mode": "enforce",
  "agents": {
    "reviewer": {
      "provider": "gemini",
      "model": "gemini-2.5-flash",
      "api_key_env": "GEMINI_API_KEY",
      "system_prompt": "You review short Python functions. Name one problem, or say OK.",
      "max_tokens": 512,
      "max_turns": 10
    }
  }
}
```

The program:

<!-- example: needs a model and its key -->
```naab
use agent

main {
    let reviewer = agent.create("reviewer")
    let reply = agent.send(reviewer, "def mean(xs): return sum(xs) / len(xs)")
    print(reply["content"])
    print(reply["usage"]["output_tokens"], "tokens")
}
```

`provider` is `gemini` or `anthropic`. The key stays in the environment variable that `api_key_env` names. The program never needs to read it.

## 20.2 What a Reply Goes Through

The engine checks a reply before your program sees it:

*   Secrets: a reply holding something shaped like a key or password stops the run, unless `code_quality.no_secrets` is set to `false`.
*   Form: `output_contract` can require JSON with certain fields.
*   Drift: with `behavioral_sequences` and `context_drift` on, the engine scores how far an agent has moved from its task, and can hold its replies, question it, or stop it.

A model's text is also marked as untrusted, so taint tracking can keep it out of a shell block or a file.

## 20.3 Budgets

`agent_dispatch.hard_stop` caps the whole run. Every call to a model counts, retries included:

```json
{
  "agent_dispatch": {
    "max_concurrent": 4,
    "hard_stop": {
      "max_calls_per_run": 100,
      "max_tokens_per_run": 200000
    }
  }
}
```

`agent.dispatch_status()` shows what has been used.

## 20.4 Several Agents

| Function | What it does |
|---|---|
| `agent.batch(requests)` | Send to several agents at the same time |
| `agent.fan_out(handles, message)` | Send one message to several agents |
| `agent.pipeline(handles, message)` | Give each agent the reply of the one before |
| `agent.propose(handle, message, n)` | Ask for several candidate replies without keeping any |
| `agent.commit(handle, candidate)` | Keep one of them |
| `agent.register_tool(name, fn, schema)` | Let agents call a NAAb function, when `govern.json` allows it |

Several agents checking each other is only as good as the order they run in. A script can forget the check, or fill in the result itself.

## 20.5 Shapes: Pipelines the Engine Runs

A shape describes the steps in `govern.json`: who does each step, what it reads, the one step allowed to write each field, and how often it may repeat. The engine runs it and keeps the record:

<!-- example: needs a model and its key -->
```naab
use agent

fn run_tests(record) {
    let ok = record["candidate_code"].contains("def ")
    let errors = if ok { [] } else { ["defines no function"] }
    return {"validation_passed": ok, "validation_errors": errors}
}

main {
    let result = agent.run_shape("PipelineState", {"raw_request": "sum a list"})
    print(result["status"])
}
```

The program cannot set `validation_passed`, skip `run_tests`, or publish code the tests did not pass. `examples/shape_pipeline/` holds the whole project.

## 20.6 Guidance

`guidance.sources` lists documents with the project's own knowledge. When the engine refuses something, or an agent starts to drift, it adds the section that fits:

```json
{
  "guidance": { "sources": ["docs/agent-playbook.md"] }
}
```

A `govern.json` that says nothing about guidance still shows matching sections of `CLAUDE.md`, `AGENTS.md`, `gemini.md`, `.github/copilot-instructions.md` and `README.md` beside a refusal.

## 20.7 NAAb as a Tool for an Assistant

`naab-lang mcp` lets an assistant that speaks the Model Context Protocol run NAAb programs under the project's `govern.json`. Every call runs in its own process, and a caller can ask for narrower permissions than the project gives, never wider ones. The [README](../../README.md#mcp-server) shows how to connect a client.

**Next Chapter:** [Chapter 21](chapter21.md) is the governance reference.
