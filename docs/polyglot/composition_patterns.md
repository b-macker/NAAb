# Combining Languages

Patterns for programs that use more than one language. Each one runs as shown.

## Hand Structured Results On

End a block in an expression. NAAb gets a list, dictionary or number, and the next block can take it by name.

```naab
main {
    let orders = [
        {"item": "tea", "qty": 2, "price": 3.5},
        {"item": "cup", "qty": 1, "price": 9.0}
    ]

    let totals = <<python[orders]
by_item = {o["item"]: o["qty"] * o["price"] for o in orders}
{"items": by_item, "sum": sum(by_item.values())}
    >>

    let label = <<javascript[totals]
Object.entries(totals.items).map(([k, v]) => `${k}: ${v.toFixed(2)}`).join(", ")
    >>

    print(label)                // Output: tea: 7.00, cup: 9.00
    print(totals["sum"])        // Output: 16
}
```

Names that a block does not list in its brackets are not available inside it.

## Query with SQL, Compute in Python

SQL blocks share one database for the whole run. Bound names are query parameters, never text in the query.

```naab
main {
    <<sql
CREATE TABLE visits (page TEXT, ms INTEGER);
INSERT INTO visits VALUES ('home', 120), ('home', 80), ('docs', 300);
    >>

    let page = "home"
    let rows = <<sql[page]
SELECT ms FROM visits WHERE page = :page ORDER BY ms
    >>

    let middle = <<python[rows]
import statistics
statistics.median([r["ms"] for r in rows])
    >>
    print(middle)               // Output: 100
}
```

## Check What Comes Back

Text from a compiled or shell block is text. Convert it, and check it, before you use it.

```naab
fn word_count(path) {
    let raw = <<python[path]
len(open(path).read().split())
    >>
    if type(raw) != "int" {
        throw "expected a number, got " + type(raw)
    }
    return raw
}

main {
    file.write("notes.txt", "one two three")
    print(word_count("notes.txt"))      // Output: 3
    file.delete("notes.txt")
}
```

## Fall Back When a Block Fails

```naab
fn parse_amount(text) {
    try {
        return <<python[text]
round(float(text), 2)
        >>
    } catch (e) {
        return 0.0
    }
}

main {
    print(parse_amount("12.345"))       // Output: 12.35
    print(parse_amount("n/a"))          // Output: 0
}
```

A refusal by a hard or soft governance rule ends the program. `catch` does not see it.

## Run Code Chosen at Run Time

A block's text is fixed when you write the program. For text that is only known later, use `codegen`. It applies the same checks and refuses code that came from a model unless `codegen.allow_tainted_code` says otherwise.

```naab
use codegen

main {
    let wanted = "sum"
    let source = "print(" + wanted + "(xs))"
    let r = codegen.run_with_args("python", source, {"xs": [1, 2, 3]})
    print(r["output"])                  // Output: 6
}
```

## Which Language?

See [The Language-Choice Check](optimization_guide.md#choosing-a-language-yourself).
