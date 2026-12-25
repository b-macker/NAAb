# Chapter 5: Polyglot Blocks

A polyglot block is code in another language, written inside a NAAb program. NAAb runs it and gives back its value.

## 5.1 The `<<language` Syntax

```naab
main {
    let total = <<python
sum(range(1, 11))
    >>
    print(total)                            // Output: 55
}
```

The opening `<<python` ends its line, the code follows, and the closing `>>` stands at the start of its own line. The code may be indented as a whole.

### 5.1.1 Languages

| Where it runs | Languages |
|---|---|
| Inside NAAb's process | `python` (`py`), `javascript` (`js`), `sql` |
| In its own interpreter | `shell` (`sh`, `bash`), `ruby` (`rb`), `php`, `node`, `typescript` (`ts`), `julia` |
| Compiled, then run | `cpp`, `rust`, `go`, `csharp` (`cs`), `nim`, `zig` |

JavaScript and SQL are part of NAAb. Every other language must be installed. Python runs inside NAAb where its shared library is there to load, and as a separate program elsewhere ([chapter 6](chapter06.md#61-python)). `naab-lang version` lists the ones NAAb knows, and `naab-lang calibrate` tries the ones on your machine.

Which of them your project may use is decided by its `govern.json`: `languages.allowed` names them, and every language outside the first row also needs `capabilities.shell.enabled`, because a separate program can start others.

## 5.2 Passing Values In

List the variables a block may use in square brackets. NAAb declares them in the block's language:

```naab
main {
    let name = "Ada"
    let scores = [81, 93, 77]
    let options = {"debug": true}

    let line = <<python[name, scores, options]
f"{name}: best {max(scores)}, debug {options['debug']}"
    >>
    print(line)                             // Output: Ada: best 93, debug True

    let upper = <<javascript[name]
name.toUpperCase()
    >>
    print(upper)                            // Output: ADA
}
```

Only the listed variables are visible. The block gets copies, so changing one there changes nothing in NAAb. A string arrives as text and is never run as code, whatever it contains.

## 5.3 Getting a Value Out

In Python and JavaScript, the value of a block is its last expression:

```naab
main {
    let stats = <<python
import statistics
data = [2, 4, 4, 5]
{
    "mean": statistics.mean(data),
    "median": statistics.median(data)
}
    >>
    print(stats["mean"], stats["median"])   // Output: 3.75 4

    let tenths = <<javascript
[10, 20, 30].map(x => x / 10)
    >>
    print(tenths)                           // Output: [1, 2, 3]
}
```

A Python or JavaScript block that ends in a statement (`for`, an assignment) has no value; NAAb gives what a Python block printed, or `null`.

For a language that runs as a separate program, the value is what the block prints to standard output. C++ and Rust blocks may also end in an expression.

## 5.4 When a Block Fails

An error in a block is an error in the program, and `try` catches it:

```naab
main {
    try {
        <<python
int("not a number")
        >>
    } catch (e) {
        print("the block failed")           // Output: the block failed
    }
}
```

It is the same in every language. A shell block fails when its last command does; a compiled block fails when its program ends with an exit status other than 0.

**Next Chapter:** [Chapter 6](chapter06.md) goes through the languages one by one.
