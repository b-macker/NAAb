# Chapter 14: Testing and Quality Assurance

A NAAb test is a program that raises an error when something is wrong.

## 14.1 Writing Unit Tests


```naab
// test_math.naab

fn assert_eq(actual: int, expected: int, message: string) {
    if actual != expected {
        throw "Assertion failed: " + message + ". Expected " + expected + ", got " + actual
    }
}

fn test_addition() {
    let sum = 10 + 20
    assert_eq(sum, 30, "10 + 20 should be 30")
    print("test_addition passed")
}

main {
    try {
        test_addition()
    } catch (e) {
        print("Test Failed:", e)
    }
}
```

## 14.2 Testing Polyglot Code

```naab
fn test_python_integration() {
    let input = 10
    let result: int = <<python[input]
    input * 2
    >>
    
    if result != 20 {
        throw "Python doubling failed"
    }
    print("test_python_integration passed")
}
```

## 14.3 Counting Results

When a file holds many checks, let each test function return how many passed, and add them up:

```naab
fn test_array_ops() {
    let passed = 0
    let total = 0

    // Test 1: push
    total = total + 1
    let arr = [1, 2, 3]
    arr.push(4)
    if arr.length() == 4 { passed = passed + 1 }

    // Test 2: pop
    total = total + 1
    let last = arr.pop()
    if last == 4 { passed = passed + 1 }

    return [passed, total]
}

fn test_string_ops() {
    let passed = 0
    let total = 0

    total = total + 1
    if string.upper("hello") == "HELLO" { passed = passed + 1 }

    return [passed, total]
}

main {
    let total_passed = 0
    let total_tests = 0

    let r1 = test_array_ops()
    total_passed = total_passed + r1[0]
    total_tests = total_tests + r1[1]
    print(f"test_array_ops: {r1[0]}/{r1[1]}")

    let r2 = test_string_ops()
    total_passed = total_passed + r2[0]
    total_tests = total_tests + r2[1]
    print(f"test_string_ops: {r2[0]}/{r2[1]}")

    print(f"\nTotal: {total_passed}/{total_tests}")
}
```

## 14.4 Running Tests

A test file is an ordinary program: it passes when it exits 0. End it with `throw` when something failed, so that a script or CI sees it:

```bash
for t in tests/*.naab; do
    naab-lang "$t" > /dev/null || echo "FAIL $t"
done
```

## 14.5 Checking Without Running

`naab-gov lint` parses a file, compiles it and applies the project's governance checks, and runs none of it:

```bash
naab-gov lint app.naab
naab-gov lint app.naab --sarif results.sarif     # for GitHub code scanning
```

`naab-gov check --language python --file block.py` checks code in another language.

## 14.6 Contracts

A contract in `govern.json` says what a function must do. NAAb checks it at every call, so a stub or a wrong result stops the run. The comparison includes the type: a division gives a decimal, so the example expects `75.0`, not `75`.

```json
{
  "contracts": {
    "functions": {
      "discount": {
        "requires": "price >= 0 && percent >= 0 && percent <= 100",
        "ensures": "result >= 0 && result <= price",
        "must_produce": [
          { "args": [100, 25], "expect": 75.0 }
        ]
      },
      "next_action": {
        "return_one_of": ["attack", "defend", "flee"]
      }
    }
  }
}
```

`naab-gov contracts app.naab` looks for inputs that break a `requires`/`ensures` pair by running the function on many of them, simplest first.

## 14.7 The Scanner

`naab-lang --scan PATH` reads source files in other languages and reports secrets, unsafe calls, unfinished code and more, without a `govern.json`:

```bash
naab-lang --scan src/ --governance-sarif results.sarif
```

**Next Chapter:** [Chapter 15](chapter15.md) covers speed.
