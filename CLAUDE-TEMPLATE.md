# Writing NAAb: a Guide for Coding Assistants

Copy this file into a project as `CLAUDE.md` (or `AGENTS.md`) and fill in the last section.

NAAb is a scripting language. A `.naab` file can hold blocks in Python, JavaScript, SQL, shell and ten other languages. A `govern.json` in the project says what programs may do, and NAAb refuses the rest.

## Commands

```bash
naab-lang program.naab [args]     # run
naab-gov lint program.naab        # check against govern.json without running
naab-gov context rule:NAME        # what a rule is, and why it is set
```

Exit codes: 0 finished, 1 error, 2 quality gate, 3 refused by governance, 4 `govern.json` problem.

## The Shape of a File

Only `use`, `import`, `export`, `struct`, `enum`, `fn` and `main` may stand outside a function. Variables and constants go inside `main` or a function.

```naab
use csv

struct Order {
    id: int
    amount: float
}

fn total(orders) {
    let sum = 0.0
    for order in orders { sum = sum + order.amount }
    return sum
}

main {
    let orders = []
    for row in csv.parse_dict("id,amount\n1,20.5\n2,4.5") {
        orders.push(new Order { id: int(row["id"]), amount: float(row["amount"]) })
    }
    print(total(orders))                    // Output: 25
}
```

Statements end at the line end. No semicolons are needed.

## Syntax That Differs From Other Languages

| Write | Not |
|---|---|
| `fn(x) { return x * 2 }` | `(x) => x * 2`, `lambda x: x * 2` |
| `else if` | `elif` |
| `catch (e) { }` | `catch e { }` |
| `let y = if a { 1 } else { 2 }` | `a ? 1 : 2` |
| `x += 1` | `x++` |
| `==`, `!=` | `===`, `!==` |
| `new Point { x: 1, y: 2 }` | `Point(1, 2)` |
| `for [key, value] in dict { }` | `for (key, value) in dict { }` |
| `let` for a variable, `const` for a constant | `var` |
| `true`, `false`, `null` | `True`, `False`, `None` |

Each branch of an `if` used as a value, and each arm of a `match`, is one expression:

```naab
fn grade(points) {
    return match points {
        100 => "perfect",
        p if p >= 60 => "passed",
        _ => "failed"
    }
}

main {
    print(grade(100), grade(75), grade(10))         // Output: perfect passed failed

    let name = null
    print(name ?? "nobody")                         // Output: nobody
    print("${1 + 1} items", "a literal \${name}")   // Output: 2 items a literal ${name}

    for i in 0..3 { print(i) }                      // Output: 0
    for i in 1..=2 { print(i) }                     // Output: 1
}
```

`0..3` stops before 3. `1..=2` includes 2.

## Values

- Whole numbers have 32 bits, and going past the limit is an error. Use a decimal such as `3000000000.0` for larger ones.
- `/` always gives a decimal: `7 / 2` is `3.5`. Use `int(a / b)` for a whole number.
- `int(text)`, `float(text)` and `string(value)` convert. `"5" + 3` is `"53"`.
- `0`, `""` and `null` count as false. An empty list or dictionary counts as true.
- `let b = a` copies a list or dictionary. A function argument is the caller's own list, and changes to it show there.
- `d["key"]` is an error when the key is missing. `d.get("key")` gives `null`, and `d.get("key", 0)` gives 0.
- A type after `:` or `->` is checked when the program runs. An `int` is not accepted where a `float` is declared.

## Functions You Will Need

| Task | Use |
|---|---|
| Length | `list.length()`, `text.length()`, `len(x)` |
| Lists | `push`, `pop`, `contains`, `slice`, `join`, `reverse`, `first`, `last` as methods; `a + b` joins two |
| Map, filter, reduce | `array.map_fn(list, f)`, `array.filter_fn(list, f)`, `array.reduce_fn(list, f, start)` |
| Sort | `list.sort()` changes the list, `list.sorted()` gives a new one; both take `fn(a, b) { return a - b }` |
| Text | `upper`, `lower`, `trim`, `split`, `replace`, `contains`, `starts_with`, `substring`, `slice` as methods |
| Dictionaries | `has`, `get`, `keys`, `values`, `merge` as methods |
| JSON | `json.parse(text)`, `json.stringify(value)`, `json.pretty(value)` |
| Files | `file.read`, `file.write`, `file.append`, `file.read_lines`, `file.exists` |
| Environment, arguments | `env.get(name, default)`, `env.get_args()` |
| Time | `time.now()` in seconds, `time.now_millis()`, `time.format_timestamp(t, "%Y-%m-%d")` |
| Hashes | `crypto.sha256(text)` |
| Patterns | `use regex`, then `regex.search` (true or false), `regex.find` (the match), `regex.find_all`, `regex.replace` |

`array`, `bolo`, `crypto`, `debug`, `dict`, `env`, `file`, `http`, `io`, `json`, `math`, `string` and `time` need no `use`. The others do: `agent`, `codegen`, `collections`, `csv`, `governance`, `log`, `orchestra`, `path`, `process`, `regex`, `uuid`, `validate`. The [API reference](https://github.com/b-macker/NAAb/blob/master/docs/API_REFERENCE.md) lists every function. If a name is not in it, it does not exist.

## Other Files

```naab
// shapes.naab
export struct Circle { r: float }
export fn area(c) { return math.PI * c.r * c.r }
```

```naab
import {Circle, area} from "./shapes.naab"
import * as shapes from "./shapes.naab"

main {
    print(area(new Circle { r: 1.0 }) > 3.14)               // Output: true
    print(shapes.area(new shapes.Circle { r: 2.0 }) > 12.5) // Output: true
}
```

Paths are relative to the file that imports. Only exported names can be used.

## Blocks in Other Languages

```naab
main {
    let orders = [{"item": "tea", "count": 3}, {"item": "mugs", "count": 1}]

    let summary = <<python[orders]
from collections import Counter
counts = Counter()
for o in orders:
    counts[o["item"]] += o["count"]
{"total": sum(counts.values()), "items": sorted(counts)}
    >>

    print(summary["total"], summary["items"])       // Output: 4 [mugs, tea]
}
```

- `>>` stands alone on its own line. A block cannot be written on one line.
- A block sees only the variables named in the brackets: `<<python[orders, rate]`. Do not declare them again inside.
- The value is the last expression. Do not write `return`. A Python block that ends in a statement gives what it printed, as text, or `null`.
- Python and JavaScript give back numbers, lists and dictionaries as they are. Shell and compiled languages give text.
- JavaScript runs without Node: no `require`, no `fetch`, no file access.
- A dictionary as the last JavaScript expression needs parentheses: `({total: 3})`.
- Prefer NAAb's own functions for text, lists, JSON and files. Use a block for a library, or for a language that clearly suits the task.

## Errors

```naab
fn load(text) {
    if text == "" { throw "nothing to load" }
    return json.parse(text)
}

main {
    try {
        load("")
    } catch (e) {
        print("could not load:", e)         // Output: could not load: nothing to load
    }
}
```

Catch an error only where you can do something about it. A governance refusal cannot be caught at the hard or soft level.

## Working Under Governance

Run `naab-gov lint` after each change. When something is refused, read the message: it names the rule, the line, the reason, and shows a repaired example.

- Finish what you write. Checks refuse `TODO`, stubs, empty functions, made-up results, swallowed errors and phrases such as "simplified version".
- Do not work around a rule by renaming, splitting or encoding the code. Fix the cause, or tell the user that the rule and the task conflict.
- Do not edit `govern.json`, its `.sig` file or the trusted keys. If a setting has to change, say which one and why, and let the user decide.
- Do not put keys or passwords in code. Read them with `env.get()`.
- When a function has a contract in `govern.json`, its result must match in type too: `75` is not `75.0`.
- Code a model wrote, file contents and environment values can be marked as untrusted. Pass them through a function named `sanitize_...` or `validate_...` that really checks them before they reach a file, a shell or the network.

## This Project

*Fill this in.*

- What the program does:
- Files and what each is for:
- Languages allowed by `govern.json`:
- How to run it and how to test it:
- Anything an assistant should never do here:
