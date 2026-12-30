# Chapter 1: Introduction to NAAb

## 1.1 What is NAAb? The Orchestration Philosophy

NAAb is a scripting language for programs written in more than one language, with a governance engine built into its runtime. You write the control flow in NAAb and put Python, JavaScript, C++, Rust, Go, SQL or shell code directly inside it, where that language does the job best: **orchestrate in NAAb, compute in the best language for the task.**

The governance engine reads the project's `govern.json` and checks what a program may do before it does it: which languages it may use, which files, hosts and environment variables it may reach, what its code and output may contain. That matters most when the code was written by a model. [Chapter 21](chapter21.md) covers it; until then every example here runs under the `govern.json` that `naab-lang init` writes.

## 1.2 Key Features at a Glance

*   **Polyglot blocks**: Python, JavaScript, TypeScript, Shell, Go, Nim, Rust, C++, C#, Ruby, PHP, Zig, Julia and SQL, with variables passed in and values returned.
*   **Governance**: `govern.json` limits what a program can do, at three levels: hard (refused), soft (refused unless overridden) and advisory (a warning).
*   **Checked types**: a declared parameter, return, variable or field type is checked when the value arrives.
*   **Pipelines**: `|>` passes a value through a chain of functions.
*   **Agents**: calls to language models, with budgets, tools and drift detection ([Chapter 20](chapter20.md)).
*   **Kobans**: `naab-lang build` packs a program and its rules into one file that runs without installing NAAb ([one-file apps](../one-file-apps.md)).
*   **Familiar constructs**: structs, enums, pattern matching, closures, generators, `async`/`await` and `try`/`catch`.

## 1.3 Setting Up Your NAAb Development Environment

You need two programs: `naab-lang` runs programs, `naab-gov` works with `govern.json`.

### 1.3.1 Installation

Download a release for Linux, macOS or Windows, or build from source: [INSTALL.md](../../INSTALL.md) has both. Then check it:

```bash
naab-lang --version
```

NAAb needs a `govern.json` to run a program. Make one for your project:

```bash
mkdir my-project && cd my-project
naab-lang init
```

The file it writes allows Python and shell blocks. To choose others, name them: `naab-lang init --languages python,javascript,sql`. Those three run inside NAAb's own process (Python [not always](chapter06.md#61-python)). Every other language runs as a separate program. The sandbox refuses the shell, Node and Ruby, and stops some others from working, until `govern.json` says `"security": {"sandbox_level": "elevated"}`.

### 1.3.2 The NAAb REPL (Read-Eval-Print Loop)

`naab-lang --repl` evaluates what you type:

```
>>> let x = 10
>>> print(x * 2)
20
>>> "Hello, " + "World!"
Hello, World!
```

The REPL reads no `govern.json`, so it refuses to start in a directory where one is enforced. Start it somewhere else.

## 1.4 Your First NAAb Program: "Hello, World!"

Let's write the canonical first program to ensure everything is working correctly.

Create a new file named `hello.naab` with the following content:

```naab
// hello.naab
main {
    print("Hello, NAAb!")
}
```

Now run it:

```bash
naab-lang hello.naab
```

It prints `Hello, NAAb!`. The lines around it, starting with `[governance]`, name the `govern.json` that was loaded, warn about what it leaves open, and end with the verdict: `-- Governance: PASS`.

### 1.4.1 Understanding the Entry Point: `main {}`

**IMPORTANT:** NAAb uses `main { ... }` as the program entry point. This is a special top-level construct, **not a function definition**.

✅ **Correct syntax:**
```naab
main {
    print("Hello, NAAb!")
}
```

❌ **Common mistake (will fail):**
<!-- example: error -->
```naab
fn main() {  // ERROR: NAAb uses 'main {}' as the entry point
    print("Hello, NAAb!")
}
```

`main` is not a function: it takes no parameters, returns nothing and cannot be called.

## 1.5 How a Program Runs

1.  The **lexer** and **parser** turn the file into a syntax tree. An error here names the line and suggests a fix.
2.  **Governance** loads `govern.json` and checks the program's text: secrets, banned functions, unfinished code and the project's own rules.
3.  The **compiler** turns the tree into bytecode, and the **VM** runs it.
4.  Each call that reaches outside the program (a file, a host, an environment variable, another process, a polyglot block) asks governance first. A refusal at the hard level ends the run with exit code 3, and a program cannot catch it.

An older engine, the tree-walker (`--tree-walk`), interprets the syntax tree directly. It is kept for comparison and cannot run under an enforced `govern.json`.

### 1.5.1 Where a Polyglot Block Runs

*   **Inside NAAb's process**: Python (the CPython on your machine), JavaScript (QuickJS) and SQL (an in-memory SQLite).
*   **In that language's own interpreter**: Shell, Ruby, PHP, TypeScript, Julia and Node.js. The first and last keep one process for the whole run.
*   **Compiled, then run**: C++, Rust, Go, C#, Nim and Zig. NAAb writes the source to a temporary directory and runs the result.

Lists, dicts, numbers, strings and booleans are converted on the way in and on the way out. The [architecture page](../ARCHITECTURE.md) shows where each part lives in the source.

## 1.6 Common Beginner Mistakes

When learning NAAb, developers coming from other languages often encounter a few common pitfalls. Here are the most frequent mistakes and how to avoid them:

### 1.6.1 Using `fn main()` Instead of `main {}`

❌ **Mistake:**
<!-- example: error -->
```naab
fn main() {  // ERROR!
    print("Hello!")
}
```

✅ **Correct:**
```naab
main {
    print("Hello!")
}
```

**Why:** As explained in Section 1.4.1, `main` is a special entry point construct, not a function.

---

### 1.6.2 Forgetting `use` for a Module That Needs It

`array`, `crypto`, `dict`, `env`, `file`, `http`, `io`, `json`, `math`, `string` and `time` are always there. The other modules (`regex`, `path`, `process`, `csv`, `log`, `uuid` and more) need a `use` line.

❌ **Mistake:**
<!-- example: error -->
```naab
main {
    print(regex.find_all("one two", "[a-z]+"))  // ERROR: Undefined variable 'regex'
}
```

✅ **Correct:**
```naab
use regex

main {
    print(regex.find_all("one two", "[a-z]+"))
}
```

---

### 1.6.3 Reading a Key That Is Not There

❌ **Mistake:**
<!-- example: error -->
```naab
main {
    let person = {"name": "Alice"}
    print(person["age"])  // ERROR: Key 'age' not found
}
```

✅ **Correct:**
```naab
main {
    let person = {"name": "Alice"}
    print(person.get("age", 0))
}
```

---

### 1.6.4 A Polyglot Block on One Line

❌ **Mistake:**
<!-- example: error -->
```naab
main {
    let result = <<python 1 + 2 >>  // ERROR: polyglot blocks span several lines
}
```

✅ **Correct:**
```naab
main {
    let result = <<python
1 + 2
    >>
    print(result)
}
```

---

### 1.6.5 Declaring a Variable Outside `main`

❌ **Mistake:**
<!-- example: error -->
```naab
let limit = 10  // ERROR: only declarations are allowed at the top level

main {
    print(limit)
}
```

✅ **Correct:** declare it inside `main` or a function, or export it from a module:
```naab
export let limit = 10

main {
    print(limit)
}
```

---

**Next Chapter:** In [Chapter 2](chapter02.md), we'll dive deep into NAAb's type system, including variables, primitives, collections (arrays and dictionaries), and user-defined structs. We'll clarify the important distinction between structs (which use dot notation) and dictionaries (which use bracket notation).
