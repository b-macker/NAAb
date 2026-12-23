# Chapter 11: Pipelines

A pipeline passes a value through a chain of functions. Each function can be written in the language that suits it, and the chain reads the same.

## 11.1 A Pipeline in Two Languages

```naab
fn parse(text) {
    return <<python[text]
import csv, io
[dict(row) for row in csv.DictReader(io.StringIO(text))]
    >>
}

fn only_paid(rows) {
    return <<javascript[rows]
rows.filter(r => r.status === "paid")
    >>
}

fn total(rows) {
    let sum = 0
    for row in rows { sum = sum + float(row["amount"]) }
    return sum
}

main {
    let orders = "id,status,amount\n1,paid,20\n2,open,99\n3,paid,22.5"

    let result = orders
        |> parse
        |> only_paid
        |> total

    print(result)                           // Output: 42.5
}
```

`value |> f` is `f(value)`, and `value |> f(x)` is `f(value, x)`.

## 11.2 Checking Between Steps

A step in another language can return something you did not expect. Declared types catch that where it happens:

```naab
struct Order {
    id: int
    amount: float
}

fn to_order(row: dict) -> Order {
    return new Order { id: row["id"], amount: row["amount"] }
}

main {
    let rows = <<python
[{"id": 1, "amount": 20.0}, {"id": 2, "amount": "n/a"}]
    >>

    for row in rows {
        try {
            print("order", to_order(row).id)        // Output: order 1
        } catch (e) {
            print("skipped", row["id"])             // Output: skipped 2
        }
    }
}
```

## 11.3 Pipelines of Agents

`agent.pipeline()` passes a prompt through several agents, and `agent.run_shape()` runs a pipeline that `govern.json` describes: which stage may write which field, what must hold before a stage runs, and how often it may be retried. The engine keeps the record, so the program cannot skip a step or fill in a result itself. [Chapter 20](chapter20.md) and `examples/shape_pipeline/` show both.

**Next Chapter:** [Chapter 12](chapter12.md) covers errors.
