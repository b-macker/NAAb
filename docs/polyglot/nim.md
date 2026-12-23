# Nim Blocks

A `<<nim>>` block is compiled and run. It needs the `nim` compiler (1.6 or later) on `PATH`: `apt install nim`, `brew install nim`, or [nim-lang.org](https://nim-lang.org/install.html).

```naab
main {
    let words = ["tea", "cup", "spoon"]
    let factor = 2

    let line = <<nim[words, factor]
import std/[strutils, sequtils]
let lengths = words.mapIt(it.len * factor)
echo words.join("+").toUpperAscii, " ", lengths.foldl(a + b)
    >>
    print(line)                 // Output: TEA+CUP+SPOON 22
}
```

- A block may end in an expression, or print its result. Either way NAAb gets text. Use `int(text)` or `float(text)` for a number.
- Numbers, strings, booleans and lists of one kind can be bound. A dictionary cannot: bind `json.stringify(value)` and parse it.
- `import` lines come first in the block.
- The compiler runs each time the block does. Put the whole loop inside the block.
- A project needs `nim` in `languages.allowed`, and must not disable the shell.

A compiler error reaches NAAb as an error you can catch:

<!-- example: error -->
```naab
main {
    let n = <<nim
let count: int = "three"
echo count
    >>
}
```
