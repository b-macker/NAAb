# Chapter 2: Variables, Types, and Mutability

In NAAb, understanding how to declare variables, work with different data types, and manage mutability is fundamental. This chapter dives into the core aspects of data handling within the language.

## 2.1 Declaring Variables with `let`

Variables in NAAb are declared using the `let` keyword. Once declared, a variable can hold a value of any type, as NAAb supports type inference. You can also explicitly specify a type using a colon (`:`) followed by the type name.

```naab
main {
    // Type inferred: int
    let count = 10

    // Type inferred: string
    let message = "Hello, NAAb!"

    // Explicit type declaration
    let temperature: float = 25.5

    // Boolean value
    let is_active: bool = true

    print("Count:", count)          // Output: Count: 10
    print("Message:", message)      // Output: Message: Hello, NAAb!
    print("Temperature:", temperature) // Output: Temperature: 25.5
    print("Is Active:", is_active)     // Output: Is Active: true
}
```

Variables declared with `let` are mutable by default. You can reassign their values.

```naab
main {
    let score = 100
    print("Initial score:", score) // Output: Initial score: 100

    score = 150 // Reassigning the value
    print("New score:", score)     // Output: New score: 150
}
```
A name declared with `const` cannot be reassigned.

A declared type is checked when the variable is declared, not on later assignments. An `int` is not a `float`: `let temperature: float = 25` is an error, `25.0` is not.

**Where `let` goes:** inside `main {}` or a function. At the top level of a file, only an exported variable is allowed (`export let limit = 10`).

## 2.2 Primitive Data Types

NAAb supports a concise set of primitive data types:

*   **`int`**: For whole numbers (e.g., `42`, `-5`, `0`).
*   **`float`**: For decimal numbers (e.g., `3.14`, `0.0`, `-1.5`).
*   **`string`**: For sequences of characters, in double or single quotes (e.g., `"hello world"`, `'hello'`).
*   **`bool`**: For boolean values, either `true` or `false`.

```naab
main {
    let int_val: int = 123
    let float_val: float = 45.67
    let string_val: string = "NAAb is awesome"
    let bool_val: bool = false

    print("Int:", int_val)
    print("Float:", float_val)
    print("String:", string_val)
    print("Bool:", bool_val)
}
```

### 2.2.1 String Interpolation and Escapes

Every string literal evaluates `${...}` as a NAAb expression. An f-string
(`f"..."`) also accepts a bare `{...}`:

```naab
main {
    let name = "Ada"
    let n = 3
    print("Hello ${name}, you have ${n * 2} messages")   // Hello Ada, you have 6 messages
    print(f"Hello {name}")                                // Hello Ada
}
```

Because **every** `${...}` is evaluated, text that uses the same syntax for
something else (JavaScript template literals, shell variables, templating
languages) has to be escaped. Write `\${` for a literal `${`, and in f-strings
`\{` and `\}` for literal braces:

```naab
main {
    let name = "Ada"
    print("Template literal: `\${user.name}`")   // Template literal: `${user.name}`
    print("Shell variable: echo \${HOME}")       // Shell variable: echo ${HOME}
    print(f"Literal braces: \{name\}")           // Literal braces: {name}
}
```

Better still, put JavaScript in a `<<javascript ... >>` block rather than a
NAAb string. Inside a polyglot block, `${...}` belongs to that language.

A `\$` that is not followed by `{` keeps its backslash, so shell text such as
`"echo \$HOME"` reaches the shell unchanged.

## 2.3 Compound Data Types: Arrays and Dictionaries

Beyond primitives, NAAb provides built-in support for common compound data types: arrays and dictionaries.

### 2.3.1 Arrays

Arrays (often called lists in other languages) are ordered collections of values. They are declared using square brackets `[]`.

```naab
main {
    let numbers = [10, 20, 30, 40]             // Array of ints
    let names: array<string> = ["Alice", "Bob"] // Explicit type: array of strings
    let mixed_array = [1, "two", true]         // Dynamically typed array

    print("Numbers:", numbers)       // Output: Numbers: [10, 20, 30, 40]
    print("First name:", names[0])   // Output: First name: Alice

    // Accessing elements
    print("Third number:", numbers[2]) // Output: Third number: 30
}
```

A significant feature in NAAb is the ability to modify array elements in place using index assignment.

```naab
main {
    let colors = ["red", "green", "blue"]
    print("Original colors:", colors) // Output: Original colors: [red, green, blue]

    colors[1] = "yellow" // Modifying an element
    print("Modified colors:", colors) // Output: Modified colors: [red, yellow, blue]

    // Attempting to access an out-of-bounds index will result in a runtime error.
}
```

### 2.3.2 Dictionaries: Syntax and Access Patterns

Dictionaries (also known as maps or hash tables) are unordered collections of key-value pairs. Keys must be strings, and values can be of any type. They are declared using curly braces `{}`.

```naab
main {
    let person = {
        "name": "Alice",
        "age": 30,
        is_student: true        // an unquoted key is the string "is_student"
    }
    let settings: dict<string, any> = {"debug_mode": false}

    print(person["name"])                   // Output: Alice
    print(person.age)                       // Output: 30

    person["age"] = 31                      // change a value
    person["city"] = "New York"             // add a key
    print(person["age"], person["city"])    // Output: 31 New York

    print(person.get("email", "none"))      // Output: none
}
```

`dict["key"]` and `dict.key` read the same value. Both are errors when the key is missing, so read a key that may be absent with `.get(key, default)`.

## 2.4 User-Defined Types: Structs

NAAb allows you to define custom data structures called `structs`. Structs are blueprints for creating objects that group related data together. They provide type safety and improved code readability compared to untyped dictionaries.

### 2.4.1 Defining Structs

Structs are defined using the `struct` keyword, followed by the struct's name and a block containing its fields and their types.

```naab
// Define a Point struct outside of main
struct Point {
    x: int;
    y: int;
    label: string;
}

// Define a User struct
struct User {
    id: int;
    username: string;
    email: string;
    is_active: bool;
}

main {
    // ... struct usage ...
}
```

### 2.4.2 Instantiating Structs with `new`

To create an instance of a struct, use the `new` keyword followed by the struct's name and a block containing the field values.

```naab
// Define a Point struct
struct Point {
    x: int;
    y: int;
    label: string;
}

main {
    let origin = new Point {
        x: 0,
        y: 0,
        label: "Origin"
    }

    let target = new Point {
        x: 100,
        y: 200,
        label: "Target"
    }

    print("Origin:", origin.label, "at (", origin.x, ", ", origin.y, ")")
    print("Target X:", target.x)

    // Accessing and modifying fields
    origin.x = 5
    print("Modified Origin X:", origin.x) // Output: Modified Origin X: 5
}
```
Each field's declared type is checked when the struct is built: `new Point { x: "five", ... }` is an error. Assigning to a field later is not checked.

### 2.4.3 Struct or Dictionary?

| | Struct | Dictionary |
|---------|--------|------------|
| **Fields** | Fixed by the declaration; all are required | Any string key, added at any time |
| **Access** | `obj.field` | `d["key"]`, `d.key`, `d.get("key", default)` |
| **Types** | Checked when the struct is built | Not checked |
| **Use it for** | Data whose fields you know: a user, a point, an order | Parsed JSON, or keys you learn at run time |

A common pattern is to read outside data as a dictionary and turn it into a struct, so that a missing field or a wrong type is reported there and not later:

```naab
struct User {
    name: string
    age: int
}

fn to_user(data: dict) -> User {
    return new User { name: data["name"], age: data["age"] }
}

main {
    let data = json.parse('{"name": "Alice", "age": 30}')
    let user = to_user(data)
    print(user.name, user.age)              // Output: Alice 30
}
```

## 2.5 Enums

Enums (enumerations) allow you to define a type by enumerating its possible values. They are useful for representing a fixed set of states or options.

```naab
enum Status {
    Pending,
    Active,
    Completed,
    Failed
}

struct Task {
    id: int,
    status: Status
}

main {
    let task = new Task {
        id: 1,
        status: Status.Pending
    }

    if task.status == Status.Pending {
        print("Task is pending")
        task.status = Status.Active
    }
}
```

## 2.6 Advanced Types: Generics and Null Safety


### 2.6.1 Generics

Generics allow you to write flexible, reusable code that works with different types without sacrificing type safety. You can define generic structs and functions that operate on type parameters, which are specified when the struct or function is used.

```naab
// Define a generic Box struct
struct Box<T> {
    value: T;
}

// Define a generic identity function
fn identity<T>(x: T) -> T {
    return x
}

main {
    let int_box = new Box<int> { value: 123 }
    let string_box = new Box<string> { value: "generic" }
    print("Int Box:", int_box.value)

    // A generic function infers its type
    let result_int = identity(42)
    let result_string = identity("test")
    print("Identity Int:", result_int)
}
```
### 2.6.2 Null Safety

A type cannot hold `null` unless it ends in `?`. This is checked where a value meets a declared type: a parameter, a return value, a struct field, or a variable's declaration.

```naab
fn shout(text: string) -> string {
    return text.upper()
}

main {
    let greeting: string? = null            // `?` allows null
    print(greeting ?? "nothing yet")        // Output: nothing yet

    greeting = "hello"
    print(shout(greeting))                  // Output: HELLO
}
```

<!-- example: error -->
```naab
main {
    let name: string = null                 // ERROR: Null safety error
}
```

`??` gives a default for a null value, and `?.` reads a member of a value that may be null:

```naab
main {
    let settings = {"server": {"port": 8080}}
    print(settings?.server?.port)           // Output: 8080

    let nothing = null
    print(nothing?.port)                    // Output: null
}
```

## 2.7 Scope and Shadowing

In NAAb, variables have a defined scope, which determines where they can be accessed in your program. NAAb uses block-level scoping, meaning a variable declared within a block (like `main` or an `if` statement) is only accessible within that block.

```naab
main {
    let outer_var = "I am outside" // Accessible throughout main

    if (true) {
        let inner_var = "I am inside the if block" // Only accessible here
        print("Inside if:", outer_var)
        print("Inside if:", inner_var)
    }

    // print("Outside if:", inner_var) // ERROR: Undefined variable 'inner_var'

    let x = 10
    if (true) {
        let x = 20 // This `x` shadows the outer `x` within this block
        print("Inner x:", x) // Output: Inner x: 20
    }
    print("Outer x:", x) // Output: Outer x: 10
}
```
Shadowing allows you to declare a new variable with the same name in an inner scope. This new variable temporarily "hides" the outer variable, but the outer variable's value remains unchanged.

## 2.8 Reserved Keywords

These words cannot be used as names. They are case-sensitive.

*   **Control flow**: `if`, `else`, `for`, `while`, `break`, `continue`, `return`, `yield`
*   **Errors**: `try`, `catch`, `throw`, `finally`
*   **Declarations**: `let`, `const`, `struct`, `interface`, `new`, `async`, `main`
*   **Values**: `true`, `false`, `null`

Words such as `match`, `enum`, `use`, `fn` and `config` have a meaning only where the grammar expects them. They can be used as variable names, though a name that is also a keyword is harder to read.

**Next Chapter:** [Chapter 3](chapter03.md) covers conditions and loops.
