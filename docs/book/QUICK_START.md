# NAAb Quick Start Guide

**Get productive with NAAb in 5 minutes.**

This guide covers the essential syntax and patterns you need to start writing NAAb programs. For comprehensive details, see [The NAAb Programming Language Book](chapter01.md).

---

## Entry Point

NAAb programs start with a `main` block (NOT a function).

✅ **Correct:**
```naab
main {
    io.write("Hello, NAAb!\n")
}
```

❌ **Wrong:**
<!-- example: error -->
```naab
fn main() {  // ERROR: NAAb uses 'main {}' as the entry point
    io.write("Hello, NAAb!\n")
}
```

**Why?** The `main` construct is a special top-level entry point, not a function definition.

---

## Data Types

### Primitives
```naab
let count: int = 42
let price: float = 19.99
let name: string = "Alice"
let active: bool = true
```

### Collections

**Arrays:**
```naab
let numbers = [1, 2, 3, 4, 5]
let first = numbers[0]  // Access by index

// Modify in place
numbers[1] = 10
```

**Dictionaries:**
```naab
let person = {
    "name": "Alice",
    "age": 30,
    active: true        // an unquoted key is the string "active"
}

let name = person["name"]                   // bracket notation
let age = person.age                        // or a dot, for a key you know is there
let city = person.get("city", "unknown")    // a default for a key that may be missing
```

Reading a key that is not there is an error, in either notation. Use `.get()` when it may be missing.

**Structs:**
```naab
struct Person {
    name: string
    age: int
}

main {
    let alice = new Person {
        name: "Alice",
        age: 30
    }

    io.write(alice.name, "\n")
    alice.age = 31  // Modify field
}
```

### Quick Comparison: Structs vs. Dictionaries

| Feature | Struct | Dictionary |
|---------|--------|------------|
| **Fields** | Fixed by the declaration | Any string key |
| **Access** | `obj.field` | `dict["key"]`, `dict.key`, `dict.get("key", default)` |
| **Types** | Each field's declared type is checked when it is built | Any value |
| **When to use** | Known structure | Dynamic or JSON data |

---

## Functions

### Define Functions
```naab
fn add(x: int, y: int) -> int {
    return x + y
}

fn greet(name: string) -> string {
    return "Hello, " + name
}

main {
    let sum = add(5, 3)
    let greeting = greet("World")
}
```

### Export Functions (for modules)
```naab
// In calculator.naab
export fn double(x: int) -> int {
    return x * 2
}

export fn square(x: int) -> int {
    return x * x
}
```

---

## Module System

### Standard Library Modules

The common modules (`array`, `crypto`, `dict`, `env`, `file`, `http`, `io`, `json`, `math`, `string`, `time`) are always there. A `use` line gives one a shorter name. The others need one:

```naab
use string as str
use regex
use path

main {
    io.write("Hello\n")                    // no `use` needed

    let upper = str.upper("hello")
    let data = json.parse('{"key": "value"}')
    let words = regex.find_all("one two", "[a-z]+")
    let file_name = path.basename("reports/june.csv")
    io.write(upper, " ", data["key"], " ", words, " ", file_name, "\n")
}
```

**Some of the 25 modules** (the [API reference](../API_REFERENCE.md) has all of them):
- `io` - Input/output (`write`, `read_line`, `write_error`)
- `string` - String operations (`upper`, `lower`, `split`, `join`)
- `array` - Array operations (`push`, `pop`, `map_fn`, `filter_fn`)
- `json` - JSON (`parse`, `stringify`)
- `time` - Time (`now`, `sleep`, `format_timestamp`)
- `math` - Math functions (`sqrt`, `pow`, `abs`, `floor`, `ceil`)
- `file` - Files (`read`, `write`, `exists`, `delete`)
- `env` - Environment variables (`get`, `set_var`)
- `http` - HTTP requests (`get`, `post`)

### Custom Modules

Another file is a module. `use` takes its name, `import` takes named functions from its path:

<!-- example: needs utils/helpers.naab -->
```naab
// In main.naab, beside calculator.naab and utils/helpers.naab
use calculator as calc
use utils.helpers as helpers
import {square} from "./calculator.naab"

main {
    io.write("Result: ", calc.double(21), "\n")
    io.write("Square: ", square(5), "\n")
}
```

Only what a module marks `export` can be used from outside it. A module that exports nothing keeps everything public.

---

## Polyglot Blocks

Execute code from other languages inline!

The value of the last expression is the value of the block. The closing `>>` goes on a line of its own.

### Simple Expression
```naab
main {
    let result = <<python
42 + 8
    >>

    let upper = <<javascript
"hello".toUpperCase()
    >>

    io.write("Result: ", result, "\n")
    io.write("Upper: ", upper, "\n")
}
```

### With Variable Binding
Pass NAAb variables to inline code:

```naab
main {
    let count = 10
    let factor = 2.5

    // Pass variables with [var1, var2] syntax
    let result = <<python[count, factor]
count * factor
    >>

    print(result)                   // Output: 25
}
```

### Multi-line Code Blocks
```naab
main {
    let data = [1, 2, 3, 4, 5]

    let result = <<python[data]
import statistics
statistics.mean(data) * 2
    >>

    io.write("Mean doubled: ", result, "\n")
}
```

### Polyglot Blocks in Functions

Polyglot blocks work inside functions and exported functions too:

```naab
// In stats.naab
export fn calculate_stats(numbers: list<int>) -> dict<string, float> {
    let result = <<python[numbers]
import statistics
{
    "mean": statistics.mean(numbers),
    "std": statistics.pstdev(numbers),
    "sum": float(sum(numbers))
}
    >>
    return result
}
```

### Supported Languages
- In NAAb's own process: `python`, `javascript` (QuickJS), `sql` (an in-memory SQLite)
- Run by their own interpreter: `shell` / `sh`, `ruby`, `php`, `typescript`, `julia`, `node`
- Compiled, then run: `cpp`, `rust`, `go`, `csharp`, `nim`, `zig`

A language outside the first group must be installed on the machine. Most also need `"security": {"sandbox_level": "elevated"}` in `govern.json`. A project that disables the shell can run the first group only.

---

## Control Flow

### Conditionals
```naab
main {
    let age = 25

    if age >= 18 {
        io.write("Adult\n")
    } else if age >= 13 {
        io.write("Teenager\n")
    } else {
        io.write("Child\n")
    }
}
```

### Loops

**While loop:**
```naab
main {
    let i = 0
    while i < 5 {
        io.write("Count: ", i, "\n")
        i = i + 1
    }
}
```

**For-in loop:**
```naab
main {
    let numbers = [10, 20, 30, 40]

    for num in numbers {
        io.write("Number: ", num, "\n")
    }

    // With range
    for i in 0..5 {  // Exclusive: 0, 1, 2, 3, 4
        io.write("Index: ", i, "\n")
    }

    for i in 0..=5 {  // Inclusive: 0, 1, 2, 3, 4, 5
        io.write("Index: ", i, "\n")
    }
}
```

---

## Common Beginner Mistakes

### 1. Using `fn main()`
❌ **Wrong:** `fn main() { ... }`
✅ **Right:** `main { ... }`

### 2. A Polyglot Block on One Line
❌ **Wrong:** `<<python 42 + 8 >>`
✅ **Right:** the code and the closing `>>` on their own lines

### 3. Reading a Key That May Be Missing
❌ **Wrong:** `d["maybe"]` (an error when the key is absent)
✅ **Right:** `d.get("maybe", default)`

### 4. `let` or `const` Outside `main` and Functions
❌ **Wrong:** `let x = 1` at the top of a file
✅ **Right:** `export let x = 1` in a module, or inside `main {}` or a function

### 5. Forgetting `use` for a Module That Needs It
`regex`, `path`, `process`, `csv`, `log`, `uuid`, `validate`, `collections`, `agent`, `codegen`, `orchestra` and `governance` need a `use` line.

---

## Complete Example

```naab
// calculator.naab
export fn advanced_calc(numbers: list<float>) -> dict<string, float> {
    let stats = <<python[numbers]
import statistics
{
    "mean": statistics.mean(numbers),
    "median": statistics.median(numbers),
    "std": statistics.pstdev(numbers)
}
    >>
    return stats
}
```

```naab
// main.naab
use calculator as calc

main {
    // Settings
    let config = {
        "threshold": 10.5,
        "enabled": true
    }

    // Array of numbers
    let data = [12.5, 15.0, 18.3, 22.1, 19.8]

    // Call exported function with polyglot block
    let stats = calc.advanced_calc(data)

    // Read values by key
    io.write("Mean: ", stats["mean"], "\n")
    io.write("Median: ", stats["median"], "\n")
    io.write("Std Dev: ", stats["std"], "\n")

    // Conditional based on threshold
    if stats["mean"] > config["threshold"] {
        io.write("Above threshold!\n")
    }
}
```

**Run it:**
```bash
naab-lang init                      # once per project: writes govern.json
naab-lang main.naab
```

---

## Next Steps

1. **Read the Book:** [Chapter 1: Introduction](chapter01.md)
2. **Take the tour:** [the language tour](../language-tour.md), every program on it checked in CI
3. **Try larger programs:** [`examples/`](../../examples/) and `docs/book/verification/ch0_full_projects/`
4. **Give your program to someone:** [`naab-lang build`](../one-file-apps.md) packs it with its rules into a koban, one file that runs without installing NAAb

---

## Getting Help

- **Documentation:** this book, and the [API reference](../API_REFERENCE.md)
- **Problems:** <https://github.com/b-macker/NAAb/issues>
