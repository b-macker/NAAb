# Chapter 7: Lists, Dictionaries and Sets

The functions in this chapter can be written two ways. `array.length(numbers)` and `numbers.length()` do the same thing.

## 7.1 Lists

```naab
main {
    let numbers = [42, 17, 8, 91]

    print(numbers.length())                 // Output: 4
    print(numbers.contains(17))             // Output: true
    print(numbers[0], numbers[-1])          // Output: 42 91

    numbers.push(3)
    print(numbers)                          // Output: [42, 17, 8, 91, 3]
    print(numbers.pop())                    // Output: 3

    print(numbers.sorted())                 // Output: [8, 17, 42, 91]
    print(numbers)                          // Output: [42, 17, 8, 91]
}
```

`sorted()` gives a new list. `sort()` changes the list it is called on. Both take a function that says which of two items comes first:

```naab
main {
    let words = ["pear", "fig", "banana"]
    words.sort(fn(a, b) { return a.length() - b.length() })
    print(words)                            // Output: [fig, pear, banana]
}
```

### 7.1.1 `map`, `filter` and `reduce`

```naab
main {
    let numbers = [1, 2, 3, 4, 5]

    print(array.map_fn(numbers, fn(x) { return x * 2 }))                // Output: [2, 4, 6, 8, 10]
    print(array.filter_fn(numbers, fn(x) { return x % 2 == 0 }))        // Output: [2, 4]
    print(array.reduce_fn(numbers, fn(sum, x) { return sum + x }, 0))   // Output: 15
}
```

### 7.1.2 When a List Is Copied

`let b = a` makes a copy. A function argument and a loop variable do not: they are the caller's list.

```naab
fn add_item(items) {
    items.push("new")
}

main {
    let original = ["a"]
    let copy = original
    copy.push("b")
    print(original, copy)                   // Output: [a] [a, b]

    add_item(original)
    print(original)                         // Output: [a, new]
}
```

A function that should leave its caller's list alone starts with `let mine = items`. Dictionaries work the same way.

## 7.2 Dictionaries

```naab
main {
    let stock = {"apples": 3, "pears": 0}

    stock["plums"] = 7
    print(stock.get("plums", 0), stock.get("figs", 0))      // Output: 7 0
    print(stock.has("pears"))                               // Output: true
    print(stock.keys().sorted())                            // Output: [apples, pears, plums]

    for name in stock.keys().sorted() {
        if stock[name] == 0 { print("out of", name) }       // Output: out of pears
    }
}
```

## 7.3 Sets

A set is a list without repeats. The `collections` functions give back a new set:

```naab
use collections

main {
    let seen = collections.Set()
    seen = collections.set_add(seen, "apple")
    seen = collections.set_add(seen, "pear")
    seen = collections.set_add(seen, "apple")

    print(collections.set_size(seen))                       // Output: 2
    print(collections.set_contains(seen, "pear"))           // Output: true

    seen = collections.set_remove(seen, "apple")
    print(seen)                                             // Output: [pear]
}
```

## 7.4 Native or Polyglot?

A call to one of these functions stays inside NAAb. A polyglot block has to convert its values both ways, and a language outside NAAb's process also has to start a program. For sorting, filtering and text work, use the native functions. Use a block for a library NAAb does not have, or to do a whole loop of heavy work in one go.

**Next Chapter:** [Chapter 8](chapter08.md) covers text and numbers.
