# Chapter 6: The Languages

[Chapter 5](chapter05.md) covers what every polyglot block shares. This chapter covers what differs between languages.

## 6.1 Python

NAAb runs the Python that `python3` names on your machine inside its own process. The value of a block is its last expression, and all blocks share one namespace, so a name set in one block is there in the next:

<!-- example: Python inside NAAb -->
```naab
main {
    <<python
import statistics
def spread(values):
    return max(values) - min(values)
    >>

    let data = [12, 45, 67, 23, 89]
    let result = <<python[data]
{"mean": statistics.mean(data), "spread": spread(data)}
    >>
    print(result["mean"], result["spread"])     // Output: 47.2 77
}
```

Python blocks run one at a time, also when several `async` functions start them.

Where NAAb finds no shared library for your Python, and on Windows, each block runs in its own `python3` program. Its value comes back the same way, but a name set in one block is gone in the next. `naab-lang version` says which applies, and [INSTALL.md](../../INSTALL.md#python-blocks) how to change it.

A separate `python3` is outside NAAb's own checks. In a project that enforces its rules, on Linux and macOS, NAAb refuses the block unless the operating system can stand in for those checks. It can only on Linux with Landlock, at sandbox level `elevated` or `unrestricted`, with no network rules and no blocked imports.

## 6.2 JavaScript

JavaScript runs inside NAAb's process, in QuickJS. It is the language itself, without Node.js or a browser: no `require`, no `fetch`, no file access. Use `<<node>>` when you need those.

```naab
main {
    let user = {"name": "Alice", "roles": ["admin", "editor"]}

    let card = <<javascript[user]
const roles = user.roles.map(r => r.toUpperCase());
({
    title: `${user.name} (${roles.join(", ")})`,
    admin: user.roles.includes("admin")
})
    >>
    print(card["title"])                        // Output: Alice (ADMIN, EDITOR)
}
```

`const` and `let` belong to the block they are in.

## 6.3 SQL

`<<sql>>` runs on an SQLite database that lives in memory for the length of the run. Bound variables are SQL parameters, written `:name`, so a value can never change the statement:

```naab
main {
    <<sql
CREATE TABLE users (name TEXT, age INTEGER);
INSERT INTO users VALUES ('Ada', 36), ('Grace', 45), ('Alan', 41);
    >>

    let min_age = 40
    let rows = <<sql[min_age]
SELECT name, age FROM users WHERE age >= :min_age ORDER BY age DESC
    >>
    print(rows[0]["name"], rows[0]["age"])      // Output: Grace 45
    print(rows.length())                        // Output: 2
}
```

The database cannot reach files: `ATTACH` and extensions are refused.

## 6.4 Shell

The value of a shell block is what it prints. One shell process serves the whole run, so a directory change or a variable lasts into the next block. Bound variables are ordinary shell variables:

```naab
main {
    let name = "release notes"

    let answer = <<bash[name]
echo "preparing: $name" | tr a-z A-Z
    >>
    print(answer)                               // Output: PREPARING: RELEASE NOTES
}
```

Always quote `"$name"`, as in any shell script. A block whose last command fails raises an error.

A project needs `capabilities.shell.enabled` for this. It is the widest permission `govern.json` can give, because a shell can start any program on the machine.

## 6.5 Compiled Languages

C++, Rust, Go, C#, Nim and Zig blocks are compiled and then run. The first run of a block is slow. A C++ block that runs again in the same program is not compiled again.

You write the body; NAAb adds the `main` function around it. A C++ or Rust block may end in an expression. In any of them, what the block prints is its value:

```naab
main {
    let n = 6

    let sorted = <<cpp[n]
#include <algorithm>
std::vector<int> v = {5, 1, 4, 2, 3, n};
std::sort(v.begin(), v.end());
std::string out;
for (int x : v) out += std::to_string(x);
out
    >>
    print(sorted)                               // Output: 123456

    let total = <<rust[n]
let squares: i32 = (1..=n).map(|x| x * x).sum();
squares
    >>
    print(total)                                // Output: 91
}
```

A C++ block gets `<iostream>`, `<string>`, `<vector>` and `<map>`. Write an `#include` line for anything else.

## 6.6 What Each Type Becomes

| NAAb | Python | JavaScript, Node, TypeScript | Ruby, PHP | Shell | C++ | Rust, Go |
|---|---|---|---|---|---|---|
| number | number | number | number | text | number | number |
| string | `str` | string | string | text | string | string |
| boolean | `bool` | boolean | boolean | `1` or `0` | `bool` | `bool` |
| list | `list` | array | array | JSON text | not supported | list |
| dict | `dict` | object | hash, array | JSON text | not supported | Go: `map` |
| `null` | `None` | `null` | `nil`, `null` | empty text | not supported | not supported |

For a language that does not take a list or dict, pass `json.stringify(value)` and parse it there.

C#, Zig and Julia blocks cannot take variables yet.

On the way back, Python and JavaScript values become NAAb values of the same type, nested as deep as 64 levels. Other languages give text, or a number when the text is one.

**Next Chapter:** [Chapter 7](chapter07.md) covers lists, dictionaries and sets.
