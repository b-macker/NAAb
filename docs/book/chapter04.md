# Chapter 4: Functions and Modules

Functions are fundamental building blocks of any programming language, allowing you to encapsulate logic and promote code reuse. Modules provide a way to organize your code into logical units. This chapter covers how to define and use functions, work with higher-order functions, leverage the pipeline operator, and manage code organization with NAAb's module system.

## 4.1 Defining Functions with `fn`

In NAAb, functions are declared using the `fn` keyword, followed by the function name, a list of parameters (with optional type annotations), an optional return type annotation, and the function body enclosed in curly braces.

```naab
// Define a function that adds two integers
fn add(a: int, b: int) -> int {
    return a + b
}

// No return type: this function returns nothing
fn greet(name: string) {
    print("Hello, " + name + "!")
}

main {
    let result = add(10, 20)
    print("10 + 20 =", result) // Output: 10 + 20 = 30

    greet("NAAb User") // Output: Hello, NAAb User!
}
```

### Parameters and Return Types

*   **Parameters**: Each parameter consists of a name and an optional type annotation (e.g., `param_name: Type`). If the type is omitted, it defaults to `any` (dynamic typing).
*   **Return Type**: The type after the arrow (`-> int`). When it is given, the returned value is checked against it. Without it, a function may return anything; one that returns nothing gives `null`.
*   **Default values**: `fn greet(name = "friend")` makes an argument optional.

## 4.2 Higher-Order Functions and Closures

NAAb treats functions as first-class citizens, meaning they can be passed as arguments to other functions, returned from functions, and assigned to variables. Functions that operate on or return other functions are known as higher-order functions. NAAb also supports closures, where functions can "capture" and remember variables from their surrounding scope.

```naab
// A simple function to be passed around
fn multiply_by_two(x: int) -> int {
    return x * 2
}

// A higher-order function that applies another function to a value
fn apply_operation(value: int, operation: function) -> int {
    return operation(value)
}

// A function returning another function (closure)
fn make_adder(x: int) -> function {
    fn adder(y: int) -> int {
        return x + y // 'adder' closes over 'x'
    }
    return adder
}

main {
    // Pass 'multiply_by_two' as an argument
    let result1 = apply_operation(5, multiply_by_two)
    print(result1) // Output: 10

    // Using the closure
    let add_five = make_adder(5)
    let result2 = add_five(10)
    print(result2) // Output: 15
}
```
**Function Types:** You can use the `function` keyword to denote a function type.

## 4.3 The Pipeline Operator (`|>`)

The pipeline operator (`|>`) is a powerful feature for chaining function calls in a readable and declarative manner. It takes the result of the expression on its left and passes it as the first argument to the function call on its right.

Consider this sequence of operations: `funcC(funcB(funcA(data)))`. With the pipeline operator, this becomes: `data |> funcA |> funcB |> funcC`.

```naab
fn increment(x: int) -> int {
    return x + 1
}

fn double(x: int) -> int {
    return x * 2
}

fn square(x: int) -> int {
    return x * x
}

main {
    let initial_value = 5

    // Chaining operations with the pipeline operator
    // 5 -> increment (6) -> double (12) -> square (144)
    let final_result = initial_value
        |> increment
        |> double
        |> square

    print("Pipeline result:", final_result) // Expected: 144

    // The pipeline operator can also pass to functions with multiple arguments
    // as the first argument. Other arguments are specified normally.
    fn subtract(a: int, b: int) -> int {
        return a - b
    }

    let subtracted_result = 100
        |> subtract(50) // Equivalent to subtract(100, 50)
    print("100 |> subtract(50) =", subtracted_result) // Expected: 50
}
```
A long chain can be split across lines, with each `|>` at the start of its line.

## 4.4 Modules

A module is a file. It marks what other files may use with `export`:

```naab
// math_utils.naab
export fn add(a: int, b: int) -> int {
    return a + b
}

export let PI: float = 3.14159

export struct Vector2 {
    x: int,
    y: int
}

export enum Operation {
    Add,
    Subtract
}

fn helper() {
    // not exported: only this file can call it
}
```

A file that exports nothing keeps everything public. The top level of a file holds `use`, `import`, `export`, `struct`, `enum`, `interface` and `fn`, and one `main {}` in the file you run. Other statements go inside a function or `main`.

### 4.4.1 Using a Module

`use` takes the module's name, without `.naab`, and looks beside the file that contains the `use` line. Dots lead into subdirectories. The module goes by its last name, or by the one you give it with `as`:

<!-- example: needs lib/text/format.naab -->
```naab
use math_utils                      // math_utils.naab
use lib.text.format as fmt          // lib/text/format.naab

main {
    print(math_utils.add(5, 3), math_utils.PI)

    let v = new math_utils.Vector2 { x: 1, y: 2 }
    print(v.x, math_utils.Operation.Add)

    print(fmt.title("hello"))
}
```

`import` takes the file's path instead, and can bring in single names:

```naab
import {add, PI as pi} from "./math_utils.naab"
import * as m from "./math_utils.naab"

main {
    print(add(5, 3), pi)
    print(m.add(1, 1))
}
```

The path includes the extension. Two modules cannot import each other.

### 4.4.2 Standard Library Modules

NAAb has 25 modules built in. Eleven common ones are always there: `array`, `crypto`, `dict`, `env`, `file`, `http`, `io`, `json`, `math`, `string` and `time`. The others need a `use` line. An alias works for all of them:

```naab
use regex
use string as str

main {
    io.write("no `use` needed for io\n")
    print(regex.find_all("one two", "[a-z]+"))
    print(str.upper("hello"))
}
```

Leaving out a line that is needed is the most common mistake here:

<!-- example: error -->
```naab
main {
    print(regex.find_all("one two", "[a-z]+"))  // ERROR: Undefined variable 'regex'
}
```

| Module | What it is for |
|--------|---------|
| `io`, `file`, `path`, `csv`, `json` | Console, files, paths and data formats |
| `string`, `regex`, `validate` | Text |
| `array`, `dict`, `collections` | Lists, dictionaries, sets |
| `math`, `time`, `uuid`, `crypto` | Numbers, dates, identifiers, hashes |
| `env`, `process`, `http`, `log` | The system around the program |
| `agent`, `orchestra`, `codegen` | Language models and the code they write |
| `governance`, `debug`, `bolo` | Looking at the run itself |

Chapters [8](chapter08.md) and [9](chapter09.md) cover the most used ones, and the [API reference](../API_REFERENCE.md) lists every function.

### 4.4.3 Polyglot Blocks in Modules

A polyglot block works in any function, exported or not:

```naab
// stats.naab
export fn summary(numbers: list) -> dict {
    return <<python[numbers]
import statistics
{
    "mean": statistics.mean(numbers),
    "median": statistics.median(numbers),
    "max": max(numbers)
}
    >>
}

export fn shout_backwards(text: string) -> string {
    return <<javascript[text]
text.toUpperCase().split('').reverse().join('')
    >>
}
```

```naab
// main.naab
use stats

main {
    print(stats.summary([10.5, 20.3, 15.7]))
    print(stats.shout_backwards("Hello"))       // Output: OLLEH
}
```

## 4.5 A Complete Example

```naab
// text_processor.naab
export fn analyze(text: string) -> dict {
    return <<python[text]
{
    "length": len(text),
    "words": len(text.split()),
    "unique_chars": len(set(text))
}
    >>
}

export fn clean(text: string) -> string {
    return text.trim().lower()
}
```

**`main.naab`**
```naab
use text_processor as tp

main {
    let text = "  Hello World from NAAb!  "
    print("Cleaned:", tp.clean(text))

    let result = text
        |> tp.clean
        |> tp.analyze
    print(result["words"], "words,", result["length"], "characters")
}
```

It prints `Cleaned: hello world from naab!` and `4 words, 22 characters`.

**Next Chapter:** In [Chapter 5](chapter05.md), we'll look at polyglot blocks: running Python, JavaScript, C++, shell and other languages inside a NAAb program.
