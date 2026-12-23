# Chapter 8: Text and Numbers

## 8.1 Strings

```naab
main {
    let message = "  Hello, NAAb World!  "
    let text = message.trim()

    print(text)                             // Output: Hello, NAAb World!
    print(text.upper())                     // Output: HELLO, NAAB WORLD!
    print(text.length())                    // Output: 18
    print(text.replace("World", "Reader"))  // Output: Hello, NAAb Reader!
    print(text.contains("NAAb"))            // Output: true
    print(text.slice(-6))                   // Output: World!
    print(text.substring(0, 5))             // Output: Hello

    let fruits = "apple,banana,cherry".split(",")
    print(fruits)                           // Output: [apple, banana, cherry]
    print(fruits.join(" | "))               // Output: apple | banana | cherry
    print("ab".repeat(3))                   // Output: ababab
}
```

Every method is also a function of the `string` module: `string.trim(message)`. Lengths and positions count bytes, so a letter outside ASCII counts as more than one.

## 8.2 Regular Expressions

```naab
use regex

main {
    let text = "Order 66 shipped, order 67 waiting"

    print(regex.search(text, "[0-9]+"))                 // Output: true
    print(regex.find(text, "[0-9]+"))                   // Output: 66
    print(regex.find_all(text, "[0-9]+"))               // Output: [66, 67]
    print(regex.replace(text, "[0-9]+", "#"))           // Output: Order # shipped, order # waiting
    print(regex.matches("67", "[0-9]+"))                // Output: true
    print(regex.matches("no. 67", "[0-9]+"))            // Output: false
}
```

`search` looks anywhere in the text. `matches` asks whether the whole text matches.

## 8.3 Math

```naab
main {
    print(math.sqrt(25), math.pow(2, 8))                // Output: 5 256
    print(math.floor(3.7), math.ceil(3.2), math.round(3.5))     // Output: 3 4 4
    print(math.min(10, 20), math.max(10, 20))           // Output: 10 20
    print(math.abs(-2.5))                               // Output: 2.5
    print(7 / 2, 7 % 2)                                 // Output: 3.5 1
    print(math.PI > 3.14)                               // Output: true
}
```

Dividing with `/` always gives a decimal number. Use `math.floor(a / b)` for a whole one.

**Next Chapter:** [Chapter 9](chapter09.md) covers files, time, environment variables and arguments.
