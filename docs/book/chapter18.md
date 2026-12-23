# Chapter 18: HTTP, JSON and CSV

## 18.1 HTTP

<!-- example: needs a network connection -->
```naab
main {
    let response = http.get("https://pypi.org/pypi/six/json")
    if !response["ok"] { throw "status " + response["status"] }

    let package = json.parse(response["body"])
    print(package["info"]["name"])

    let order = json.stringify({"item": "tea", "count": 2})
    let created = http.post("https://api.example.com/orders", order)
    print(created["status"])
}
```

`get`, `post`, `put`, `patch`, `delete` and `head` return a dictionary with `status`, `ok` (true for a status from 200 to 299), `body` (text) and `headers`. The body of a request is text, so turn a dictionary into JSON with `json.stringify()`. The last arguments, a dictionary of headers and a time limit in milliseconds, are optional.

A run without a `govern.json` needs `--allow-network`. With one, `capabilities.network` decides, and can list the hosts and ports a program may reach. Private and loopback addresses are always refused.

## 18.2 JSON

```naab
main {
    let data = json.parse("{\"name\": \"Ada\", \"scores\": [10, 20]}")
    print(data["name"], data["scores"][1])          // Output: Ada 20

    print(json.stringify({"id": 7, "tags": ["new"]}))  // Output: {"id":7,"tags":["new"]}
    print(json.pretty({"id": 7}))
}
```

`json.pretty()` writes one entry per line.

## 18.3 CSV

```naab
use csv

main {
    let text = "name,age\nAda,36\nGrace,45"

    let rows = csv.parse(text)
    print(rows[0])                                  // Output: [name, age]
    print(rows[1])                                  // Output: [Ada, 36]

    let people = csv.parse_dict(text)
    print(people[1]["name"])                        // Output: Grace
}
```

Every value is text. Use `int(value)` or `float(value)` for numbers. `csv.read(path)`, `csv.read_dict(path)` and `csv.write(path, rows)` work on files.

**Next Chapter:** [Chapter 19](chapter19.md) covers hashing and random values.
