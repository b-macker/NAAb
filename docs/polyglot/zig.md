# Zig Blocks

A `<<zig>>` block is compiled and run. It needs `zig` on `PATH` ([ziglang.org/download](https://ziglang.org/download/)). NAAb is tested with 0.14. Zig changes between versions, and code written for one may not compile with another.

```naab
main {
    let total = <<zig
const items = [_]i64{ 3, 1, 4, 1, 5 };
var sum: i64 = 0;
for (items) |x| sum += x;
sum
    >>
    print(total)                // Output: 14

    let product = <<zig
6 * 7
    >>
    print(product)              // Output: 42
}
```

- The last line is the value, written without a semicolon. NAAb gets it as text.
- `std` is ready to use. NAAb adds the `main` function around the block.
- **A Zig block cannot take variables from NAAb yet.** `<<zig[n]>>` does not compile.
- The compiler runs each time the block does.
- A project needs `zig` in `languages.allowed`, and must not disable the shell.
