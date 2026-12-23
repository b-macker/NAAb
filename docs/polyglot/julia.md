# Julia Blocks

A `<<julia>>` block is run by the `julia` program, which must be on `PATH` ([julialang.org/downloads](https://julialang.org/downloads/)). NAAb's own tests do not run Julia, so treat this executor as less certain than the others.

<!-- example: needs Julia -->
```naab
main {
    let mean = <<julia
using Statistics
mean([4.0, 8.0, 15.0])
    >>
    print(mean)
}
```

- The value is the last expression.
- **A Julia block cannot take variables from NAAb yet.**
- Starting Julia takes a second or more. Put the whole computation into one block.
- A project needs `julia` in `languages.allowed`, and must not disable the shell.
