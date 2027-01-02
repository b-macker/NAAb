# Standard Library Reference

25 modules. 13 of them are always available: `array`, `bolo`, `crypto`, `debug`, `dict`, `env`, `file`, `http`, `io`, `json`, `math`, `string` and `time`. The other 12 need `use NAME` first.

Most functions on strings, lists and dictionaries can also be called on the value: `text.upper()` is `string.upper(text)`.

---

## Quick Reference

| Module | Key functions | Restricted by the sandbox |
|--------|--------------|-------------------|
| `io` | println, print, read_line, write, write_error | Files only |
| `json` | parse, stringify, pretty, is_valid | No |
| `http` | get, post, put, delete, head, patch | Yes — blocked under `restricted` and `standard` |
| `collections` | Set, set_add, set_contains, set_remove | No |
| `string` | upper, lower, split, join, replace, contains | No |
| `array` | push, pop, map_fn, filter_fn, reduce_fn, sort | No |
| `math` | abs, sqrt, pow, floor, ceil, round, random | No |
| `time` | now, sleep, format_timestamp, parse_datetime | No |
| `env` | get, set_var, has, get_all, load_dotenv | Yes — blocked under `restricted`; blocked under `standard` (no SYS_ENV) |
| `csv` | read, write, parse, stringify | No |
| `regex` | matches, search, replace, groups, find_all | No |
| `crypto` | sha256, sha512, md5, base64_encode/decode, hash | No |
| `file` | read, write, exists, delete, list_dir, copy | Yes — blocked under `restricted` |
| `debug` | inspect, type, log, assert, trace, stack | No |
| `bolo` | scan, check_count, violations, summary | No |
| `path` | join, dirname, basename, extension, resolve | No |
| `dict` | keys, values, get_or, merge, entries | No |
| `log` | info, warn, error, debug, set_level, set_format | No |
| `uuid` | v4, v5, is_valid, nil | No |
| `validate` | email, url, ip, int_range, not_empty, length | No |
| `agent` | create, send, batch, propose, run_shape, register_tool | Needs an `agents` section in `govern.json` and a key |
| `codegen` | run, run_with_args, run_strict | Needs `codegen.enabled` in `govern.json` |
| `orchestra` | consensus_vote, enforce_convergence, select_admissible | No |
| `governance` | health, guidance, scorer, finding, evaluate | No |
| `process` | run, exit, kill, getpid | Yes — needs `elevated` and the shell enabled |

---

## Module: io

**Import:** `use io` (auto-imported; `io` is available without explicit use)

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `println` | `...args` | null | Print args joined by space, with newline |
| `print` | `...args` | null | Print args joined by space, no newline |
| `write` | `msg: string` | null | Write to stdout (pipe mode: stderr) |
| `write_error` | `msg: string` | null | Write to stderr |
| `read_line`, `input` | `prompt?: string` | string | Read a line from stdin; `""` for an empty line and at the end of the input |
| `at_end` | — | bool | Whether a read has found that the input has ended |
| `line_waiting` | `milliseconds?: int` | bool | Whether another line is already there to be read, or comes within that time (0 to 1000; 0 without a number). Only for a terminal, where it tells pasted lines from typed ones: `false` for a file or a pipe, after the end of the input, and always on Windows. On a Mac a Ctrl-D that comes together with a line counts as one more line: what is read for it is `""`, with `io.at_end()` |
| `output` | `msg: string` | null | Write to stdout regardless of pipe mode |
| `log` | `...args` | null | Print a line, like `println` |
| `read_file`, `write_file` | `path: string` (`, text: string`) | string / null | Whole-file read and write, as in `file` |
| `exists`, `list_dir` | `path: string` | bool / list | As in `file` |

**Example:**
```naab
main {
    io.println("Hello,", "World")    // "Hello, World\n"
    io.print("no newline")
    io.write("\n")
    let line = io.read_line()        // "" for an empty line, and at the end
    if line == "" && io.at_end() { io.write("nothing more to read\n") }
}
```

---

## Module: json

**Import:** `use json`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `parse` | `s: string` | any | Parse JSON string into NAAb value |
| `stringify` | `val: any` | string | Serialize NAAb value to JSON string |
| `pretty` | `val: any` | string | Serialize with indentation (2 spaces) |
| `parse_object` | `s: string` | dict | Parse JSON object, assert it is a dict |
| `parse_array` | `s: string` | list | Parse JSON array, assert it is a list |
| `is_valid` | `s: string` | bool | Returns true if s is valid JSON |

**Example:**
```naab
use json
main {
    let data = json.parse('{"name": "alice", "age": 30}')
    io.println(data["name"])            // "alice"
    let s = json.stringify(data)
    io.println(json.pretty(data))
}
```

---

## Module: http

**Import:** `use http`

**Sandbox:** Blocked under `restricted` (no `NET_CONNECT`) and `standard` (network_enabled=false).
Requires `--sandbox-level elevated` or `unrestricted`.
`file://`, `gopher://`, and `dict://` URL schemes are rejected at all sandbox levels.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `get` | `url: string` | dict | HTTP GET. Returns `{status, body, headers}` |
| `post` | `url: string, body: string \| dict \| list` | dict | HTTP POST with body |
| `put` | `url: string, body: string \| dict \| list` | dict | HTTP PUT with body |
| `delete` | `url: string` | dict | HTTP DELETE |
| `head` | `url: string` | dict | HTTP HEAD (no body in response) |
| `patch` | `url: string, body: string \| dict \| list` | dict | HTTP PATCH with body |

Response fields: `status` (int), `ok` (true from 200 to 299), `body` (string), `headers` (dict). A dictionary or list body is sent as JSON, a string as it is. The content type is `application/json` unless the headers name another.

**Example:**
<!-- example: needs a network connection -->
```naab
main {
    let resp = http.get("https://api.example.com/data")
    if resp["ok"] {
        let data = json.parse(resp["body"])
    }
    http.post("https://api.example.com/items", {"name": "tea"})
}
```

---

## Module: collections

**Import:** `use collections`

Sets: lists without duplicates. The functions give back a new set and leave the old one as it was.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `Set` | _(none)_ | set | Create an empty set |
| `set_add` | `s: set, val: any` | set | The set with the value added |
| `set_contains` | `s: set, val: any` | bool | Check membership |
| `set_remove` | `s: set, val: any` | set | The set without the value |
| `set_size` | `s: set` | int | Number of elements |

**Example:**
```naab
use collections
main {
    let s = collections.Set()
    s = collections.set_add(s, "apple")
    s = collections.set_add(s, "banana")
    s = collections.set_add(s, "apple")   // duplicate ignored
    io.println(collections.set_size(s))          // 2
    io.println(collections.set_contains(s, "apple"))  // true
}
```

---

## Module: string

**Import:** `use string`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `length` | `s: string` | int | Byte length of string |
| `upper` | `s: string` | string | Convert to uppercase |
| `lower` | `s: string` | string | Convert to lowercase |
| `trim` | `s: string` | string | Remove leading/trailing whitespace |
| `split` | `s: string, delim: string` | list | Split by delimiter |
| `join` | `parts: list, sep: string` | string | Join list elements with separator |
| `replace` | `s: string, from: string, to: string` | string | Replace all occurrences |
| `contains` | `s: string, sub: string` | bool | Check if substring present |
| `starts_with` | `s: string, prefix: string` | bool | Check prefix |
| `ends_with` | `s: string, suffix: string` | bool | Check suffix |
| `index_of` | `s: string, sub: string` | int | First index of substring (-1 if not found) |
| `substring` | `s: string, start: int, end: int` | string | Extract [start, end) |
| `slice` | `s: string, start: int, end?: int` | string | Like `substring`; a negative position counts from the end |
| `char_at` | `s: string, i: int` | string | Single character at index |
| `repeat` | `s: string, n: int` | string | Repeat string n times |
| `reverse` | `s: string` | string | Reverse characters |
| `pad_left` | `s: string, width: int, char: string` | string | Left-pad to width |
| `pad_right` | `s: string, width: int, char: string` | string | Right-pad to width |
| `format` | `template: string, ...args` | string | Printf-style format |
| `fmt` | `template: string, ...args` | string | Alias for `format` |
| `concat` | `a: string, b: string` | string | Concatenate two strings |

**Note:** Dot-notation also works: `s.upper()`, `s.contains("x")`, `s.split(",")`.

**Example:**
```naab
use string
main {
    let s = "Hello, World!"
    io.println(string.upper(s))               // "HELLO, WORLD!"
    io.println(string.split(s, ", "))         // ["Hello", "World!"]
    io.println(string.length(s))              // 13
    io.println(string.replace(s, "World", "NAAb"))  // "Hello, NAAb!"
}
```

---

## Module: array

**Import:** `use array`

**Note:** `push`, `pop`, `shift`, `unshift`, `reverse`, `sort` mutate the array in place.
Dot-notation works for most functions: `arr.push(x)`, `arr.length()`.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `length` | `arr: list` | int | Number of elements |
| `push` | `arr: list, val: any` | null | Append element (mutates) |
| `pop` | `arr: list` | any | Remove and return last element |
| `shift` | `arr: list` | any | Remove and return first element |
| `unshift` | `arr: list, val: any` | null | Prepend element (mutates) |
| `first` | `arr: list` | any | First element (no mutation) |
| `last` | `arr: list` | any | Last element (no mutation) |
| `contains` | `arr: list, val: any` | bool | Membership test |
| `index_of` | `arr: list, val: any` | int | First index of val (-1 if absent) |
| `join` | `arr: list, sep: string` | string | Concatenate elements with separator |
| `slice` | `arr: list, start: int, end: int` | list | Sub-array [start, end) |
| `reverse` | `arr: list` | null | Reverse in place |
| `sort` | `arr: list` | null | Sort in place (ascending) |
| `sorted` | `arr: list, compare?: function` | list | A sorted copy; the list itself stays as it was |
| `slice_arr` | `arr: list, start: int, end: int` | list | Items from `start` up to `end` |
| `find` | `arr: list, fn: function` | any | First element where fn(x) is true |
| `map_fn` | `arr: list, fn: function` | list | Apply fn to each element, return new list |
| `filter_fn` | `arr: list, fn: function` | list | Keep elements where fn(x) is true |
| `reduce_fn` | `arr: list, fn: function, init: any` | any | Fold left with accumulator |

**Example:**
```naab
main {
    let nums = [3, 1, 4, 1, 5, 9]
    nums.push(2)
    io.println(array.length(nums))                    // 7
    let evens = array.filter_fn(nums, fn(x) { x % 2 == 0 })
    let doubled = array.map_fn(nums, fn(x) { x * 2 })
    let sum = array.reduce_fn(nums, fn(acc, x) { acc + x }, 0)
}
```

---

## Module: math

**Import:** `use math`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `PI`, `pi` | _(none)_ | float | π ≈ 3.14159265... |
| `E`, `e` | _(none)_ | float | e ≈ 2.71828... |
| `abs` | `x: number` | number | Absolute value |
| `sqrt` | `x: float` | float | Square root |
| `pow` | `base: float, exp: float` | float | base^exp |
| `floor` | `x: float` | int | Round down |
| `ceil` | `x: float` | int | Round up |
| `round` | `x: float` | int | Round to nearest integer |
| `min` | `a: number, b: number` | number | Minimum of two values |
| `max` | `a: number, b: number` | number | Maximum of two values |
| `sin` | `x: float` | float | Sine (radians) |
| `cos` | `x: float` | float | Cosine (radians) |
| `tan` | `x: float` | float | Tangent (radians) |
| `round_to` | `x: float, digits: int` | float | Round to that many decimals |
| `random`, `rand` | _(none)_ | float | Random float in [0.0, 1.0) |

**Example:**
```naab
use math
main {
    io.println(math.PI)              // Output: 3.14159265358979
    io.println(math.sqrt(16.0))      // Output: 4
    io.println(math.pow(2.0, 10.0))  // Output: 1024
    io.println(math.round_to(3.14159, 2))  // Output: 3.14
    let r = math.random()            // e.g. 0.7341...
}
```

---

## Module: time

**Import:** `use time`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `now` | _(none)_ | float | Current time as Unix timestamp (seconds, fractional) |
| `now_millis` | _(none)_ | float | Current time in milliseconds |
| `sleep` | `seconds: float` | null | Pause execution. Use 0.01 for 10ms |
| `format_timestamp` | `ts: float, fmt: string` | string | Format Unix timestamp with strftime pattern |
| `parse_datetime` | `s: string, fmt: string` | float | Parse datetime string to Unix timestamp |
| `year` | `ts: float` | int | Year component of timestamp |
| `month` | `ts: float` | int | Month (1–12) |
| `day` | `ts: float` | int | Day of month (1–31) |
| `hour` | `ts: float` | int | Hour (0–23) |
| `minute` | `ts: float` | int | Minute (0–59) |
| `second` | `ts: float` | int | Second (0–59) |
| `weekday` | `ts: float` | int | Day of week (0=Sunday … 6=Saturday) |

**Example:**
```naab
use time
main {
    let ts = time.now()
    io.println(time.format_timestamp(ts, "%Y-%m-%d"))  // "2026-04-01"
    io.println(time.year(ts))                           // 2026
    time.sleep(0.01)                                    // sleep 10ms
}
```

---

## Module: env

**Import:** `use env`

**Sandbox:** All env functions are blocked under `restricted` (no `SYS_ENV`). Also blocked
under `standard` when using `createEnterpriseConfig()`. Requires `--sandbox-level elevated`
or `unrestricted` to access environment variables.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `get` | `name: string` | string | Get env var value (throws if missing) |
| `has` | `name: string` | bool | Check if env var exists |
| `set_var` | `name: string, val: string` | null | Set env var in process |
| `set` | `name: string, value: string` | null | Same as `set_var` |
| `delete_var` | `name: string` | null | Delete env var |
| `get_all` | _(none)_ | dict | All env vars as dict |
| `list` | _(none)_ | list | All env var names |
| `get_int` | `name: string, default: int` | int | Get as integer, with default |
| `get_float` | `name: string, default: float` | float | Get as float, with default |
| `get_bool` | `name: string, default: bool` | bool | Get as bool ("true"/"1"/"yes"), with default |
| `get_args` | _(none)_ | list | Script command-line arguments |
| `load_dotenv` | `path: string` | null | Load .env file and set vars |
| `parse_env_file` | `path: string` | dict | Parse .env file, return as dict (no side effects) |

**Example:**
```naab
use env
main {
    let home = env.get("HOME")
    let port = env.get_int("PORT", 8080)
    if env.has("DEBUG") {
        io.println("Debug mode enabled")
    }
}
```

---

## Module: csv

**Import:** `use csv`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `read` | `path: string` | list | Read CSV file, return list of lists |
| `read_dict` | `path: string` | list | Read CSV with header row, return list of dicts |
| `parse` | `s: string` | list | Parse CSV string, return list of lists |
| `parse_dict` | `s: string` | list | Parse CSV string with header, return list of dicts |
| `write` | `path: string, rows: list` | null | Write list of lists to CSV file |
| `write_dict` | `path: string, rows: list` | null | Write list of dicts to CSV file (keys → header) |
| `format_row` | `row: list` | string | Format a single row as CSV string |
| `format_rows` | `rows: list` | string | Format multiple rows as CSV string |
| `stringify` | `rows: list` | string | Alias for `format_rows` |

**Example:**
```naab
use csv
main {
    csv.write("people.csv", [["name", "age"], ["alice", 30]])
    let rows = csv.read("people.csv")
    let records = csv.read_dict("people.csv")
    print(rows[1], records[0]["name"])        // Output: [alice, 30] alice
}
```

---

## Module: regex

**Import:** `use regex`

**Note:** `groups(text, pattern)` returns `[full_match, group1, group2, ...]` — full match is
at index 0. Patterns use ECMAScript syntax: inside a bracket expression a backslash escapes, so
`[^\]]` is any character except `]` (in POSIX it would be "not a backslash" followed by `]`).
POSIX classes such as `[[:alpha:]]` and `[^[:digit:]]` mean their ASCII sets (the C locale's)
in every pattern, with or without lookaround or a backreference; an unknown class name is an
error.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `matches` | `text: string, pattern: string` | bool | True if full string matches pattern |
| `search` | `text: string, pattern: string` | bool | True if pattern found anywhere in text |
| `find` | `text: string, pattern: string` | string | First match, or empty string |
| `find_all` | `text: string, pattern: string` | list | All non-overlapping matches |
| `replace` | `text: string, pattern: string, repl: string` | string | Replace all matches |
| `replace_first` | `text: string, pattern: string, repl: string` | string | Replace first match only |
| `split` | `text: string, pattern: string` | list | Split by regex pattern |
| `groups` | `text: string, pattern: string` | list | Capture groups: `[full, g1, g2, ...]` |
| `find_groups` | `text: string, pattern: string` | list | All matches' groups: list of lists |
| `escape` | `s: string` | string | Escape regex metacharacters |
| `is_valid` | `pattern: string` | bool | Check if pattern compiles without error |
| `compile_pattern` | `pattern: string` | string | Validate and normalize pattern |

**Example:**
```naab
use regex
main {
    let m = regex.matches("2026-04-01", "\\d{4}-\\d{2}-\\d{2}")
    let g = regex.groups("2026-04-01", "(\\d{4})-(\\d{2})-(\\d{2})")
    // g == ["2026-04-01", "2026", "04", "01"]
    io.println(g[1])   // "2026"
    let parts = regex.find_all("one two three", "\\w+")
    // parts == ["one", "two", "three"]
}
```

---

## Module: crypto

**Import:** `use crypto`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `md5` | `s: string` | string | MD5 hex digest (not for security — use sha256) |
| `sha1` | `s: string` | string | SHA-1 hex digest |
| `sha256` | `s: string` | string | SHA-256 hex digest |
| `sha512` | `s: string` | string | SHA-512 hex digest |
| `hash` | `s: string, algo: string` | string | Hash with named algorithm |
| `base64_encode` | `s: string` | string | Base64-encode string |
| `base64_decode` | `s: string` | string | Base64-decode string |
| `hex_encode` | `s: string` | string | Hex-encode string |
| `hex_decode` | `s: string` | string | Hex-decode string |
| `random_bytes` | `n: int` | string | n random bytes as raw string |
| `random_string` | `n: int` | string | n-character random alphanumeric string |
| `random_int` | `min: int, max: int` | int | Random integer in [min, max] |
| `compare_digest` | `a: string, b: string` | bool | Constant-time string comparison |
| `generate_token` | `n: int` | string | URL-safe random token of n bytes |
| `hash_password` | `pw: string` | string | Hash password for storage |

**Note:** OpenSSL must be present for SHA-256/512 and hash_password. Falls back gracefully
if OpenSSL is unavailable.

**Example:**
```naab
use crypto
main {
    let h = crypto.sha256("hello world")
    let token = crypto.generate_token(32)
    let encoded = crypto.base64_encode("binary data")
    io.println(crypto.compare_digest(h, h))   // true
}
```

---

## Module: file

**Import:** `use file`

**Sandbox:** All file operations check sandbox capabilities. Under `restricted`, ALL file
operations are blocked. Under `standard`, only `allowed_read_paths` and `allowed_write_paths`
are accessible. Use `--sandbox-level elevated` for broad file access.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `read` | `path: string` | string | Read file contents as string |
| `write` | `path: string, content: string` | null | Write content to file (overwrites) |
| `append` | `path: string, content: string` | null | Append content to file |
| `exists` | `path: string` | bool | True if path exists |
| `delete` | `path: string` | null | Delete a file |
| `is_file` | `path: string` | bool | True if path is a regular file |
| `is_dir` | `path: string` | bool | True if path is a directory |
| `is_symlink` | `path: string` | bool | True if path is a symbolic link; the link is not followed |
| `can_follow` | `path: string` | bool | False if path is a link that leads nowhere, or to a place the rules do not let the program read. Asking is not refused; reading such a place is. True for a path that is not a link |
| `can_read` | `path: string` | bool | Whether the rules let the program read what is at path: a file, a folder or what a link leads to. False too for a link that leads nowhere, and for a file with a second name where the rules refuse those (`reject_hardlinks`). It says the same about a name whether something is there or not, and opens nothing. Asking about a name in a folder the program may not read is refused; reading asks the rules again |
| `list_dir` | `path: string` | list | The names in a folder, sorted |
| `create_dir` | `path: string` | null | Create directory (and parents) |
| `read_lines` | `path: string` | list | Read file as list of lines |
| `write_lines` | `path: string, lines: list` | null | Write list of lines to file |
| `copy` | `src: string, dst: string` | null | Copy file |
| `move` | `src: string, dst: string` | null | Move/rename file |
| `size` | `path: string` | int | File size in bytes |
| `basename` | `path: string` | string | Filename without directory |
| `dirname` | `path: string` | string | Directory part of path |
| `extension` | `path: string` | string | File extension (e.g. ".txt") |

**Example:**
```naab
use file
main {
    file.write("output.txt", "Hello\n")
    let content = file.read("output.txt")
    let lines = file.read_lines("output.txt")
    let entries = file.list_dir(".")
    io.println(file.basename("/home/user/script.naab"))  // "script.naab"
}
```

---

## Module: debug

**Import:** `use debug`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `inspect` | `val: any` | string | Detailed string representation of any value |
| `type` | `val: any` | string | Type name of value |
| `is_tainted` | `name: string` | bool | Whether that variable is marked as untrusted data |
| `log` | `label: string, val: any` | null | Print labeled value to stderr |
| `assert` | `cond: bool, msg: string` | null | Throw if cond is false |
| `trace` | `msg: string` | null | Print message with source location |
| `keys` | `val: any` | list | Keys of dict or struct |
| `values` | `val: any` | list | Values of dict or struct |
| `diff` | `a: any, b: any` | string | Human-readable diff of two values |
| `timer` | `fn: function` | float | Execute fn and return elapsed ms |
| `env` | _(none)_ | dict | Current interpreter environment snapshot |
| `stack` | _(none)_ | list | Current call stack frames |
| `watch` | `name: string, val: any` | null | Register value for watch output |
| `snapshot` | _(none)_ | dict | Full interpreter state snapshot |
| `compare` | `a: any, b: any` | bool | Deep equality comparison |

**Example:**
```naab
use debug
main {
    let x = {"name": "alice", "scores": [95, 87, 92]}
    io.println(debug.inspect(x))
    io.println(debug.type(x))          // "dict"
    debug.assert(debug.type(x) == "dict", "expected dict")
    let ms = debug.timer(fn() { let s = 0; for i in 0..1000 { s = s + i } })
}
```

---

## Module: bolo

**Import:** `use bolo`

Runs NAAb's checks on code you hold as text. It has its own rules, separate from the project's `govern.json`, and it only reports.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `scan` | `language: string, code: string` | list | What the checks found. Each entry has `rule`, `message`, `category`, `severity`, `level`, `line` and `passed`. |
| `violations` | _(none)_ | list | Every check of the last scan, those that passed included |
| `summary` | _(none)_ | string | The last scan as a table of text |
| `reset` | _(none)_ | null | Forget the last scan |
| `check_count` | _(none)_ | float | How many checks are switched on |
| `profiles` | _(none)_ | list | The built-in sets of rules: `standard`, `ai-governance`, `security`, `llm`, `enterprise` |
| `load_profile` | `name: string` | null | Use one of those sets |
| `load_config` | `path: string` | null | Use the rules of a `govern.json` |

**Example:**
```naab
use bolo

main {
    bolo.load_profile("security")
    let found = bolo.scan("python", "eval(user_input)")
    for item in found {
        print(item["rule"])
    }
    // Output: restrictions.dangerous_calls
    // Output: restrictions.dangerous_calls
    // Output: restrictions.code_injection
}
```

---

## Module: path

**Import:** `use path`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `join` | `...parts` | string | Join path components with OS separator |
| `dirname` | `p: string` | string | Parent directory of path |
| `basename` | `p: string` | string | Final component of path |
| `extension` | `p: string` | string | File extension including dot (e.g. `.txt`) |
| `resolve` | `p: string` | string | Resolve to absolute path |
| `is_absolute` | `p: string` | bool | True if path is absolute |
| `normalize` | `p: string` | string | Normalize `.` and `..` components |
| `exists` | `p: string` | bool | True if path exists on filesystem |

**Example:**
```naab
use path
main {
    let full = path.join("/home/user", "projects", "app.naab")
    io.println(path.basename(full))    // "app.naab"
    io.println(path.extension(full))   // ".naab"
    io.println(path.dirname(full))     // "/home/user/projects"
    io.println(path.is_absolute(full)) // true
}
```

---

## Module: dict

**Import:** `use dict`

**Note:** NAAb dicts support direct bracket access (`d["key"]`), dot notation for known keys,
and the `??` operator for safe access: `d.get("key") ?? "default"`.
Use `d.get(key)` instead of `d["key"]` to avoid throws on missing keys.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `keys` | `d: dict` | list | List of all keys |
| `values` | `d: dict` | list | List of all values |
| `has_key` | `d: dict, key: string` | bool | True if key exists |
| `get` | `d: dict, key: string` | any | The value, or null |
| `get_or` | `d: dict, key: string, default: any` | any | The value, or the default |
| `merge` | `a: dict, b: dict` | dict | A new dict with both; `b` wins |
| `entries` | `d: dict` | list | `[key, value]` pairs |
| `size` | `d: dict` | int | Number of keys |

**Example:**
```naab
use dict
main {
    let d = {"name": "alice", "age": 30}
    io.println(dict.keys(d))        // ["name", "age"]
    io.println(dict.has_key(d, "age"))  // true
    let val = d.get("missing") ?? "default"
}
```

---

## Module: log

**Import:** `use log`

Provides structured logging with levels, formats, and output targets.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `debug` | `msg: string` | null | Log at DEBUG level |
| `info` | `msg: string` | null | Log at INFO level |
| `warn` | `msg: string` | null | Log at WARN level |
| `error` | `msg: string` | null | Log at ERROR level |
| `log` | `level: string, msg: string` | null | Log at named level |
| `set_level` | `level: string` | null | Set minimum level: "debug"/"info"/"warn"/"error"/"none" |
| `get_level` | _(none)_ | string | Get current minimum level |
| `set_format` | `format: string` | null | Set output format: "text" (default) or "json" |
| `set_output` | `target: string` | null | Set output: "stderr" (default), "stdout", or file path |

Level ordering (lowest to highest): `debug` < `info` < `warn` < `error` < `none`.
Messages below the current level are silently discarded.

JSON format: `{"level":"info","msg":"...","ts":"2026-04-01T12:00:00Z"}`

**Example:**
```naab
use log
main {
    log.set_level("info")
    log.set_format("json")
    log.info("Server started")
    log.warn("High memory usage")
    log.debug("This is suppressed")   // filtered by level
    log.set_output("app.log")
    log.error("Connection failed")
}
```

---

## Module: uuid

**Import:** `use uuid`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `v4` | _(none)_ | string | Generate a random UUID v4 (uses /dev/urandom) |
| `v5` | `namespace: string, name: string` | string | Generate deterministic UUID v5 (SHA-1 based) |
| `is_valid` | `s: string` | bool | Validate UUID format (any version) |
| `nil` | _(none)_ | string | Return the nil UUID: "00000000-0000-0000-0000-000000000000" |

UUID format: `xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx` (lowercase hex with dashes).

**Example:**
```naab
use uuid
main {
    let id = uuid.v4()
    io.println(uuid.is_valid(id))        // true
    io.println(uuid.nil())               // "00000000-0000-0000-0000-000000000000"
    let stable_id = uuid.v5("6ba7b810-9dad-11d1-80b4-00c04fd430c8", "example.com")   // the DNS namespace
}
```

---

## Module: validate

**Import:** `use validate`

All functions return `bool`. Useful for input validation without polyglot.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `email` | `s: string` | bool | Valid email address format |
| `url` | `s: string` | bool | Valid HTTP/HTTPS URL |
| `ip` | `s: string` | bool | Valid IPv4 address |
| `ipv6` | `s: string` | bool | Valid IPv6 address |
| `int_range` | `val: number, min: number, max: number` | bool | Value in [min, max] (inclusive) |
| `not_empty` | `s: string` | bool | Non-empty string (after trimming whitespace) |
| `length` | `s: string, min: int, max: int` | bool | String length in [min, max] |
| `matches` | `s: string, pattern: string` | bool | Full regex match |
| `is_int` | `val: any` | bool | Value is an integer |
| `is_float` | `val: any` | bool | Value is a float |
| `is_string` | `val: any` | bool | Value is a string |

**Example:**
```naab
use validate
main {
    let email = "user@example.com"
    if validate.email(email) {
        io.println("Valid email")
    }
    if !validate.not_empty(email) {
        io.println("Email is required")
    }
    let port = 8080
    if !validate.int_range(port, 1, 65535) {
        io.println("Invalid port")
    }
}
```

---

## Module: agent

**Import:** `use agent`

Conversations with language models. Every agent is described in the `agents` section of `govern.json`: provider (`gemini` or `anthropic`), model, the environment variable that holds its key, limits and permissions. [Chapter 20](book/chapter20.md) explains how the parts fit together.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `create` | `name: string` | dict (handle) | A new conversation with the agent of that name |
| `send` | `handle, message: string` | dict | Send a message, get the reply |
| `run` | `name: string, prompt: string` | dict | `create` and `send` in one step |
| `batch` | `handles: list, messages: list` | list | Send `messages[i]` to `handles[i]` at the same time; results in order |
| `fan_out` | `handles: list, message: string` | list | Send one message to every handle at the same time |
| `pipeline` | `handles: list, message: string` | dict | Each agent gets the reply of the one before; the last reply, with `stage_traces` |
| `run_shape` | `name: string, inputs?: dict` | dict | Run a pipeline that `govern.json` describes in `shapes` |
| `propose` | `handle, message: string, n?: int` | dict | Up to `n` candidate replies; none is kept yet |
| `commit` | `handle, candidate: dict` | dict | Keep one candidate |
| `register_tool` | `name: string, fn: function, schema: dict` | bool | Let agents call a NAAb function; `govern.json` must list the tool too |
| `extract_code` | `reply: string, language: string` | string | The code inside a reply's code fences |
| `record_validation` | `handle, passed: bool, detail?: string, count?: int` | dict | Tell the engine whether the agent's work passed a test |
| `messages` | `handle` | list | The conversation so far, as the engine keeps it. Editing `handle["messages"]` changes nothing that is sent. |
| `reset` | `handle` | dict (handle) | Start the conversation over; the turns and tokens used still count |
| `usage` | `handle` | dict | Turns, tokens, retries, tool calls |
| `environment` | `handle` | dict | Limits, what is left of them, and the agent's score |
| `coherence` | `handle` | float | The agent's score, from 1.0 down to 0.0 |
| `key_health` | `name: string` | dict | `available`, `active` and `dead` API keys |
| `dispatch_status` | _(none)_ | dict | Calls, tokens and time used by the whole run |
| `check` | `name: string` | dict | Whether the agent of that name is set up to run: `valid`, `error`, `provider`, `model` |

A reply is a dict. The fields used most are `content` (text), `usage` (`input_tokens`, `output_tokens`), `truncated`, and, when the engine held the reply, `admissibility`.

**Example:**
<!-- example: needs a model and its key -->
```naab
use agent

main {
    let analyst = agent.create("analyst")
    let reply = agent.send(analyst, "Summarize: sales rose 4% in May.")
    print(reply["content"])
    print(agent.usage(analyst)["total_tokens"])
}
```

---

## Module: codegen

**Import:** `use codegen`

Runs code the program made or received while it was running. The code goes through the same checks as a block written in the file. Needs `"codegen": {"enabled": true}` in `govern.json`. Code a model wrote counts as untrusted, and needs `allow_tainted_code` as well.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `run` | `language: string, code: string` | dict | Run the code |
| `run_with_args` | `language: string, code: string, values: dict` | dict | The same, with variables set |
| `run_strict` | `language: string, code: string, values: dict` | dict | The same, and an error when the code fails |
| `supported_languages` | _(none)_ | list | Languages it can run |
| `is_enabled` | _(none)_ | bool | Whether the project allows it |

The result holds `output` (what the code printed, or its value when that is text), `exit_code`, `stderr`, `language` and `duration_ms`. To get a number or a list back, print it as JSON and parse `output`.

---

## Module: process

**Import:** `use process`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `run` | `command: string, args?: list` | dict | Run a program and wait: `stdout`, `stderr`, `exit_code` |
| `exit` | `code: int` | — | End this program |
| `kill` | `pid: int` | null | Stop another process |
| `getpid` | _(none)_ | int | This process's id |

`run` starts a program directly, without a shell. Code passed to an interpreter, as in `["-c", code]`, gets the same checks as a polyglot block.

---

## Module: orchestra

**Import:** `use orchestra`

Small helpers for work with several agents. None of them calls a model.

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `consensus_vote` | `{"votes": list}` | dict | Counts `APPROVED`, `REJECTED` and `REVIEW`; `verdict` is the majority |
| `enforce_convergence` | `reply: string, spec: dict` | dict | Does the reply match `pattern` or hold `required_fields`? `valid`, and `error` when not |
| `select_admissible` | `candidates, spec?: dict` | dict | The best candidate from `agent.propose` that the engine would accept |
| `sequential_refinement` | `handles: list, prompt: string, rounds?: int` | dict | A plan the program can follow |

**Example:**
```naab
use orchestra

main {
    let vote = orchestra.consensus_vote({"votes": ["APPROVED", "REJECTED", "APPROVED"]})
    print(vote["verdict"], vote["approved"])        // Output: APPROVED 2

    let checked = orchestra.enforce_convergence("{\"risk\": 3}", {"required_fields": ["risk", "reason"]})
    print(checked["valid"])                         // Output: false
}
```

---

## Module: governance

**Import:** `use governance`

| Function | Arguments | Returns | Description |
|----------|-----------|---------|-------------|
| `health` | _(none)_ | dict | Is governance itself working? `verdict` is `healthy`, `degraded` or `impaired` |
| `guidance` | `topic: string, source?: string, max?: int` | list | Sections of the project's guidance documents on a topic |
| `scorer` | `name: string` | int | Start a score that `scorers` in `govern.json` describes |
| `finding` | `scorer: int, rule: string, message: string, source?: string` | dict | Add a finding to it |
| `findings` | `scorer: int` | list | What was added |
| `score` | `scorer: int` | int | The total |
| `evaluate` | `scorer: int` | dict | The total and the zone it falls in |
| `parse_findings` | `reply: string` | list | Read `FINDING\|category\|description` lines from a reply |
| `calibrate` | `rule: string, weight: number, reason: string` | dict | Raise a rule's weight; lowering one is refused |
| `calibration` | _(none)_ | dict | The weights changed that way |
