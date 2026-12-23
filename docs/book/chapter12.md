# Chapter 12: Errors

## 12.1 `try`, `catch` and `finally`

```naab
fn read_age(text) {
    let age = 0
    try {
        age = int(text)
    } catch (e) {
        print("not a number:", text)
    } finally {
        print("checked", text)
    }
    return age
}

main {
    print(read_age("41"))
    print(read_age("abc"))
}
```

This prints:

```
checked 41
41
not a number: abc
checked abc
0
```

`finally` runs however the `try` or `catch` block is left: at its end, by `return`, `break` or `continue`, or by an error raised inside `catch`. Then what was under way goes on. The value of a `return` is worked out before `finally` runs, and a `return` inside `finally` does not replace it:

```naab
fn read_all(names) {
    for name in names {
        try {
            if name == "stop" { return "stopped early" }
            print("reading", name)              // Output: reading a
        } catch (e) {
            print("failed", name)
        } finally {
            print("closed", name)               // Output: closed a
        }                                       // Output: closed stop
    }
    return "read all"
}

main {
    print(read_all(["a", "stop", "b"]))         // Output: stopped early
}
```

An error raised inside `finally` replaces the one that was under way. What cannot be caught (12.3) ends the program without running `finally`.

## 12.2 Raising Your Own

`throw` takes any value. `catch` receives the same value:

```naab
fn withdraw(balance, amount) {
    if amount > balance {
        throw {"code": "too_much", "short_by": amount - balance}
    }
    return balance - amount
}

main {
    try {
        withdraw(10, 25)
    } catch (e) {
        print(e["code"], e["short_by"])     // Output: too_much 15
    }
}
```

An error nobody catches travels up through the callers and ends the program with exit code 1. The message names the file and line of each call on the way.

## 12.3 What Cannot Be Caught

A governance refusal at the **hard** level, or at **soft** without an override, ends the program with exit code 3. `catch` does not see it, because a program must not be able to work around its own rules. A refusal at the **detect** level can be caught.

The run's time limit cannot be caught either: when it is reached, the program ends with exit code 1.

| Exit code | Meaning |
|---|---|
| 0 | The program finished |
| 1 | An error nobody caught, or a file that does not parse |
| 2 | A quality gate in `govern.json` failed |
| 3 | Governance refused something |
| 4 | `govern.json` could not be loaded, or asks for something this machine cannot do |

## 12.4 Reading an Error

An error names the file and line, and says what would have worked. A misspelled function gets a suggestion:

```
Error: Unknown math function: sqr

  Did you mean: sqrt, sin, PI?
```

An error inside a polyglot block shows that language's own message.

## 12.5 The Debugger

```bash
naab-lang run --debug program.naab
```

It stops at the first statement and waits for a command:

| Command | What it does |
|---|---|
| `s` | go to the next statement, into functions |
| `n` | go to the next statement, over function calls |
| `o` | run until the current function returns |
| `c` | run until the next breakpoint |
| `b FILE:LINE` | set a breakpoint; give the file's full path, as the debugger prints it |
| `v` | show the current function's parameters |
| `p NAME` | show one of them |
| `bt` | show the calls that led here |
| `q` | stop the program |

A variable declared inside the function is not shown on the default engine. Print it instead.

**Next Chapter:** [Chapter 13](chapter13.md) covers what keeps a program within its limits.
