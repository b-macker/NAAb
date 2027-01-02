# Chapter 9: Files, Time, Environment and Arguments

`file`, `time`, `env`, `io`, `json` and `string` are always available. Writing `use file` is allowed and changes nothing. A `use` line is needed for a shorter name: `use file as fs`.

## 9.1 Input and Output

```naab
main {
    io.write("no newline at the end")
    io.write("\n")
    io.write_error("this goes to standard error\n")
}
```

`io.read_line()` reads one line of input. It answers `""` for an empty line and at the end of the input; `io.at_end()` tells the two apart. In a terminal, `io.line_waiting(200)` says whether another line comes within 200 milliseconds: nobody types that fast, so it is part of something that was pasted. A terminal hands over the last line of a paste only after Enter.

## 9.2 Files

```naab
main {
    let name = "chapter9_example.txt"

    file.write(name, "first line\n")
    file.append(name, "second line\n")

    print(file.exists(name))                // Output: true
    print(file.read_lines(name)[1])         // Output: second line

    file.delete(name)
    print(file.exists(name))                // Output: false
}
```

`file.read(name)` gives the whole file as one string. A project's `govern.json` decides which files a program may open, and `security.sandbox_level: "standard"`, the default under an enforced policy, does not let it delete any. Deleting needs `unrestricted`.

## 9.3 Time

```naab
main {
    let start = time.now_millis()
    time.sleep(0.05)
    print(time.now_millis() - start >= 50)                      // Output: true

    print(time.format_timestamp(0, "%Y-%m-%d"))                 // Output: 1970-01-01
    print(time.year(time.now()) > 2024)                         // Output: true
}
```

`time.now()` is in seconds, `time.now_millis()` in milliseconds.

## 9.4 Environment Variables

```naab
main {
    env.set("APP_MODE", "test")
    print(env.get("APP_MODE"))                      // Output: test
    print(env.get("NAAB_BOOK_MISSING"))             // Output: null
    print(env.get("NAAB_BOOK_MISSING", "default"))  // Output: default
}
```

A variable the program sets is passed on to its polyglot blocks. `capabilities.env_vars` in `govern.json` names the ones a program may not read. NAAb withholds those from its blocks too.

## 9.5 Command-Line Arguments

`env.get_args()` gives everything after the file name, as a list of strings:

```naab
main {
    let args = env.get_args()
    if args.length() == 0 {
        print("usage: naab-lang report.naab INPUT [OUTPUT]")
        return
    }
    let output = if args.length() > 1 { args[1] } else { "report.txt" }
    print("reading", args[0], "writing", output)
}
```

```bash
naab-lang report.naab data.csv "my report.txt"
```

NAAb's own options go before the file name. An option after it that NAAb knows, such as `--verbose`, works too, and the program sees it as well.

**Next Chapter:** [Chapter 10](chapter10.md) covers the block registry.
