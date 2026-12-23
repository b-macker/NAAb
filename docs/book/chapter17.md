# Chapter 17: Complete Programs

Each program in this chapter is short enough to read in one go and uses several parts of the language together.

## 17.1 A Report From a CSV File

SQL groups the rows, NAAb prints them:

```naab
use csv

fn load(text) {
    <<sql
CREATE TABLE sales (region TEXT, amount REAL);
    >>
    for row in csv.parse_dict(text) {
        let region = row["region"]
        let amount = float(row["amount"])
        <<sql[region, amount]
INSERT INTO sales VALUES (:region, :amount)
        >>
    }
}

main {
    load("region,amount\nnorth,20.5\nsouth,10\nnorth,5")

    let totals = <<sql
SELECT region, SUM(amount) AS total, COUNT(*) AS orders
FROM sales GROUP BY region ORDER BY total DESC
    >>

    for t in totals {
        print(t["region"], t["total"], t["orders"])
    }
    // Output: north 25.5 2
    // Output: south 10 1
}
```

## 17.2 A Retry Helper

```naab
fn with_retry(attempts, action) {
    let last = null
    for i in 1..=attempts {
        try {
            return action(i)
        } catch (e) {
            last = e
            print("attempt", i, "failed:", e)
        }
    }
    throw last
}

main {
    let answer = with_retry(3, fn(attempt) {
        if attempt < 3 { throw "not ready" }
        return "done"
    })
    print(answer)
    // Output: attempt 1 failed: not ready
    // Output: attempt 2 failed: not ready
    // Output: done
}
```

## 17.3 Statistics in Python, Layout in NAAb

```naab
fn describe(values) {
    return <<python[values]
import statistics
{
    "mean": round(statistics.mean(values), 2),
    "median": statistics.median(values),
    "stdev": round(statistics.stdev(values), 2),
}
    >>
}

main {
    let stats = describe([23, 45, 12, 67, 34])
    for name in stats.keys().sorted() {
        print(name.pad_right(8, " ") + stats[name])
    }
    // Output: mean    36.2
    // Output: median  34
    // Output: stdev   21.16
}
```

## 17.4 Settings With Defaults

```naab
fn settings(text) {
    let given = json.parse(text)
    let level = given.get("level", "info")
    if !["debug", "info", "error"].contains(level) {
        throw "level must be debug, info or error, not " + level
    }
    return {"level": level, "retries": given.get("retries", 3)}
}

main {
    print(settings("{\"retries\": 5}")["retries"])        // Output: 5
    print(settings("{}")["level"])                       // Output: info
    try {
        settings("{\"level\": \"loud\"}")
    } catch (e) {
        print(e)                    // Output: level must be debug, info or error, not loud
    }
}
```

## 17.5 Larger Programs in the Repository

| Directory | What it shows |
|---|---|
| `examples/quickstart` | A first project with a `govern.json` |
| `examples/governed_codegen` | Running code a model wrote, under the project's rules |
| `examples/shape_pipeline` | A plan, generate, validate, publish line that the engine runs |
| `examples/agent_harness` | A planner, workers and a verifier that check each other |
| `examples/codebase_qa` | Agents that answer questions about a codebase |

**Next Chapter:** [Chapter 18](chapter18.md) covers HTTP, JSON and CSV.
