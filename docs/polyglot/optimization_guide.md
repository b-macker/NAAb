# The Language-Choice Check

NAAb can point out a block written in a language that suits its work badly. It guesses what kind of work the block does from its text, looks up scores you wrote, and speaks up when another language scores far better.

It is a hint about style. It does not measure speed, and it plays no part in keeping a program within its limits.

## Turning It On

The check needs a table of scores in `govern.json`. Without one it says nothing.

```json
{
  "version": "5.0",
  "mode": "enforce",
  "polyglot_optimization": {
    "enabled": true,
    "enforcement_level": "soft",
    "task_language_matrix": {
      "json_processing": { "javascript": 100, "python": 95, "shell": 20 },
      "file_operations": { "shell": 100, "python": 80, "javascript": 40 }
    }
  }
}
```

The [score table](task_language_matrix.md) lists the task names and the scores in `govern-template.json`. A score is a number from 0 to 100, or `{ "score": 95, "reason": "..." }`.

| `enforcement_level` | What happens |
|---|---|
| `advisory` | Recorded in the reports only |
| `soft` | One line on standard error; the block runs |
| `hard` | The run ends, exit code 3 |

## When It Speaks

When the best language for the guessed task scores more than half as much again as the one used, or when the one used scores below 40 and the best above 80. It never suggests a language in `languages.blocked`.

```
[governance] Consider using javascript instead of python (score: 100/100 vs 10/100, +900% improvement)
```

The percentage compares the two scores. It says nothing about time.

The guess is often wrong for short blocks. If a suggestion does not fit, change the score, or leave the task out of the table.

## Where Scores Come From

1. The table in `govern.json`.
2. With `project_context` on, a line such as "prefer Go for JSON" in `CLAUDE.md` raises that language's score. NAAb decides with and without such lines, and refuses if either decision does. A project file can therefore add a refusal but not lift one.
3. Measurements of your own blocks, when `profiling` and `calibration` are on. They are kept under `~/.naab/`.

## Choosing a Language Yourself

Time it on your own data:

```naab
main {
    let numbers = 0..200000

    let started = time.now()
    let a = <<python[numbers]
sum(n * n for n in numbers)
    >>
    print("python", time.now() - started, "seconds")
    print(a)
}
```

What usually matters more than the language:

- **Starting a block costs time.** Python (where NAAb can load it), JavaScript and SQL run inside NAAb. PHP and TypeScript start a program each time. Go, Rust, C++, C#, Nim and Zig are compiled first.
- **Passing data costs time.** A bound value is written into the block as text. Pass a file path rather than a million rows.
- **One block that loops is far cheaper than a loop of blocks.**

## Verification

`polyglot_optimization.verification` compares a result across several languages. It works only under the tree-walking engine (`--tree-walk`), which enforce mode refuses. On the default engine the setting does nothing, and NAAb says so when it loads the file.
