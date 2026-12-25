# Chapter 15: Speed

## 15.1 How a Program Runs

NAAb compiles a program to bytecode and runs that on its own virtual machine. The compile step happens in memory at every start. There is also an older engine that walks the program's tree, `--tree-walk`. It is slower, and a project with an enforced `govern.json` does not allow it.

## 15.2 Measuring

```naab
fn measure(name, body) {
    let start = time.now_millis()
    body()
    print(name, "took", time.now_millis() - start, "ms")
}

main {
    measure("building a list", fn() {
        let items = []
        for i in 0..10000 { items.push(i) }
    })
}
```

`debug.timer("name")` does the same around any stretch of code: the first call starts the timer, the second prints the time. `naab-lang --profile program.naab` prints how long parsing and running took.

## 15.3 Fewer, Larger Blocks

Entering a block costs time, because its values are converted, and for most languages a program is started. Put the loop inside the block:

```naab
main {
    let items = [1, 2, 3]

    // Slow with many items: one block per item
    let slow = array.map_fn(items, fn(item) {
        return <<python[item]
item * 2
        >>
    })

    // Fast: one block for all of them
    let fast = <<python[items]
[item * 2 for item in items]
    >>

    print(slow == fast)                     // Output: true
}
```

## 15.4 What Each Language Costs to Start

| Language | What happens |
|---|---|
| Python, JavaScript, SQL | Runs inside NAAb's process. Nothing to start. Where Python is a [separate program](chapter06.md#61-python), a new process for each block. |
| Shell, Node, Ruby | One process per language, started at the first block and kept. |
| PHP, TypeScript, Julia | A new process for each block. |
| C++, Rust, Go, C#, Nim, Zig | Compiled, then run. A C++ block that runs again in the same program is not compiled again. |

For heavy arithmetic, a compiled block pays off when it does the whole loop. For text and lists, the standard library is written in C++ and needs no block at all.

**Next Chapter:** [Chapter 16](chapter16.md) covers the command-line tools.
