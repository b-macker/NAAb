# Chapter 4a: Doing Several Things at Once

A program that waits (for a network reply, a file, another program) can start the next piece of work while it waits. NAAb does this with `async` functions. For calls to language models, `agent.batch()` does it for you ([Chapter 20](chapter20.md)).

## 4a.1 `async` and `await`

Calling an `async fn` starts it and returns at once. `await` waits for its result:

```naab
async fn fetch(name, seconds) {
    time.sleep(seconds)
    return name + " done"
}

main {
    let start = time.now_millis()

    let first = fetch("first", 0.2)         // started
    let second = fetch("second", 0.2)       // started too

    print(await first, await second)        // Output: first done second done
    print(time.now_millis() - start < 390)  // Output: true
}
```

Both waits happen at the same time, so the whole takes about as long as the longer one.

`await` takes one value: `await f() + 1` means `(await f()) + 1`.

## 4a.2 What an `async` Function Can See

An `async fn` runs on copies. It gets its arguments and the program's functions, and gives back what it returns. Changing a list inside it does not change the caller's list:

```naab
async fn add_one(items) {
    items.push(1)
    return items
}

main {
    let items = [0]
    let longer = await add_one(items)
    print(items, longer)                    // Output: [0] [0, 1]
}
```

An error inside the function arrives where you `await` it:

```naab
async fn risky() {
    throw "no luck"
}

main {
    let work = risky()
    try {
        await work
    } catch (e) {
        print("caught:", e)                 // Output: caught: no luck
    }
}
```

A refusal by governance at the hard level cannot be caught there either. It ends the program.

## 4a.3 Polyglot Blocks

A polyglot block runs where it stands: the next line waits for it. Two blocks one after the other take the time of both. To overlap them, put them in `async` functions:

```naab
async fn total(numbers) {
    let result = <<javascript[numbers]
numbers.reduce((a, b) => a + b, 0)
    >>
    return result
}

main {
    let a = total([1, 2, 3])
    let b = total([4, 5, 6])
    print(await a, await b)                 // Output: 6 15
}
```

Not every language can overlap with itself:

| Blocks in `async` functions | Run at the same time? |
|---|---|
| JavaScript, PHP, TypeScript, Go, Rust, C++, C#, Nim, Zig, Julia | Yes |
| Python | No. Blocks share one interpreter and take turns |
| Shell, Ruby, Node.js | No. Each language has one process for the run, and blocks take turns |

Blocks in two different languages do overlap.

## 4a.4 Time Limits

`naab-lang --timeout N` stops the whole run after N seconds (30 by default). In `govern.json`, `limits.timeout.per_block` stops a single block, and a flag cannot raise it. A block stopped by its limit is a governance refusal, and the programs it started are stopped with it.

**Next Chapter:** [Chapter 5](chapter05.md) covers polyglot blocks themselves: passing values in, getting them out, and which language to use.
