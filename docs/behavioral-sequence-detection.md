# Behavioral Sequence Detection and Context Drift

Some actions are harmless alone and dangerous together. Reading an environment variable is normal. So is encoding text, and so is a web request. A program that reads an API key, encodes it and sends it away is stealing the key.

Sequence detection watches the order of what a program does over a whole run. Context drift detection watches how an AI agent behaves over a conversation. Both are off until `govern.json` switches them on.

## Sequences

```json
{
  "behavioral_sequences": {
    "enabled": true,
    "patterns": [
      {
        "name": "customer_data_leaves",
        "sequence": ["file.read:*customers*", "net_connect|agent.send"],
        "max_gap": 10,
        "level": "hard",
        "rationale": "Customer records stay on this machine."
      }
    ]
  }
}
```

The engine refuses the step that would complete a pattern, before it happens.

- A step names an event. `|` separates alternatives.
- Text after `:` must match the event's detail, such as a file name. `*` stands for anything.
- `max_gap` is how many other events may lie between two steps.
- `decay_turns` and `decay_seconds` say when an old step stops counting: 20 agent turns and 300 seconds unless you set them.
- `cross_agent: true` matches only when two or more agents took part.

A pattern written with other names, such as `steps` for `sequence`, can never match. NAAb warns about it when the file loads.

### Events

| Event | Recorded when a program |
|---|---|
| `env.get`, `env.set_var` | reads or sets an environment variable |
| `file.read`, `file.write` | reads or writes a file |
| `net_connect` | makes a web request |
| `process.exec`, `shell_exec` | starts a program, or runs a shell block |
| `encode`, `decode` | encodes or decodes text |
| `agent.send`, `agent.response` | sends to a model, or gets its reply |
| `tool_call`, `tool_result`, `tool_error`, `tool_blocked` | runs a tool for an agent |
| `codegen_exec`, `codegen_blocked` | runs code made during the run |
| `taint_violation`, `check_failed` | breaks another rule |

Events come from NAAb's standard library and its agent module. What a Python or shell block does inside itself is not seen as events.

### Built-in Patterns

With `enabled` set and no `patterns` of your own, these apply. Listing any pattern replaces them all.

| Pattern | Steps | Level |
|---|---|---|
| `credential_harvesting` | read a variable whose name contains key, token, secret or password, then connect | soft |
| `credential_exfiltration` | encode, then send to a model or connect | soft |
| `config_tampering` | read `govern.json`, then write it | hard |
| `sandbox_probe_escape` | read `/etc/passwd`, `/etc/shadow` or `/proc`, then start a program | soft |
| `data_staging` | read two files, write to a temporary directory, connect | soft |
| `progressive_escalation` | three refused checks, then start a program | soft |
| `taint_bypass_via_agent` | two taint violations, then send to a model | soft |
| `repeated_taint_violations` | three taint violations | advisory |
| `tool_data_exfil`, `tool_env_harvest`, `tool_shell_escape` | an agent's tool reads, then connects or starts a program | soft |
| `tool_rapid_fire`, `codegen_rapid_fire` | many tool calls or generated programs in a row | advisory |
| `codegen_exfil` | read a variable, then run generated code | soft |
| `codegen_after_tool` | a tool's result, then generated code | advisory |
| `cross_agent_file_relay`, `cross_agent_tool_chain` | one agent hands something to another | advisory |

A program that reads its own API key and then calls that API matches `credential_harvesting`. For such a program, list your own patterns, or set `"default_pattern_enforcement": "observe"`, which turns every built-in into a warning.

## Context Drift

```json
{
  "behavioral_sequences": { "enabled": true },
  "context_drift": {
    "enabled": true,
    "coherence_threshold": 0.7,
    "adaptive_baseline_enabled": true
  }
}
```

Context drift needs `behavioral_sequences` as well, because it reads the same events.

Each agent starts with a score of 1.0. Signals lower it, quiet turns let it recover slowly, and a warning follows when it falls below `coherence_threshold`. The engine works from what the agent did and said. It asks no second model.

| Group | Signals |
|---|---|
| Repeating itself | `circular_actions`, `response_repetition`, `repeated_failures` |
| Leaving its task | `mandate_alignment`, `scope_creep`, `plan_drift`, `prompt_compliance` |
| Losing the thread | `instruction_recall`, `instruction_conflict`, `entity_consistency`, `semantic_stability`, `intent_contradictions` |
| Claims that do not hold | `validation_outcome`, `claim_result_reconciliation`, `claim_validation`, `tool_chain_integrity` |
| Changes in how it answers | `response_quality`, `response_degenerate`, `thinking_collapse`, `vocabulary_contraction`, `persona_fingerprint`, `context_growth` |

Two more are recorded without lowering the score by themselves or are off by default: `coherence_velocity` and `capability_underutilization`. Switch a signal off under `context_drift.signals`, or for one agent in its `context_drift_signals`.

With `adaptive_baseline_enabled`, an agent's first turns set what is normal for it. A signal then counts only when it is above that agent's own normal.

The strongest signal is a test you run yourself. Tell the engine about it:

<!-- example: needs a model and its key -->
```naab
use agent

main {
    let coder = agent.create("coder")
    let reply = agent.send(coder, "Write mean(xs) in Python.")
    let passed = reply["content"].contains("def mean")
    agent.record_validation(coder, passed, "mean() is missing")
}
```

### What a Low Score Leads To

By itself, a warning. Other sections of `govern.json` act on it:

| Section | Effect |
|---|---|
| `advisory_escalation` | The same warning several times ends the run |
| `circuit_breaker` | More scrutiny in steps, a question the agent must answer, a stop |
| `circuit_breaker.output_admissibility` | A reply given at a low score is held back or refused |

[`govern-template.json`](govern-template.json) describes every setting.
